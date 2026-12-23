// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/knowledge.hpp>
#include <circuit/contracts/command_storage.hpp>
#include <algorithm>
#include <bit>
#include <utility>
#include <type_traits>

namespace circuit::contracts {
namespace {
// A criterion is an arbitrary JSON object key, not a resource location.
// Reject overlong sequences, surrogate code points and partial characters.
bool valid_criterion(std::string_view input) {
    if (input.empty() || input.size() > Knowledge::max_criterion_bytes) return false;
    while (!input.empty()) {
        const auto first = static_cast<unsigned char>(input.front());
        input.remove_prefix(1);
        if (first < 128) {
            if (!first) return false;
            continue;
        }
        if (first < 0xc2 || first > 0xf4) return false;
        const int n = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        if (input.size() < static_cast<std::size_t>(n)) return false;
        const auto next = static_cast<unsigned char>(input.front());
        if ((first == 0xe0 && next < 0xa0) || (first == 0xed && next >= 0xa0) ||
            (first == 0xf0 && next < 0x90) || (first == 0xf4 && next >= 0x90)) return false;
        for (int i = 0; i < n; ++i) if ((input[i] & 0xc0) != 0x80) return false;
        input.remove_prefix(n);
    }
    return true;
}

struct Encoder {
    std::vector<std::byte> out;
    void put(std::uint64_t value, int bytes) {
        for (int i = bytes - 1; i >= 0; --i)
            out.push_back(static_cast<std::byte>((value >> (8 * i)) & 255));
    }
    void text(std::string_view s) {
        put(s.size(), 2);
        auto bytes = std::as_bytes(std::span(s));
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
};

struct Decoder {
    std::span<const std::byte> in;
    template<class T>
    bool take(T& result) {
        if (in.size() < sizeof(T)) return false;
        std::make_unsigned_t<T> bits{};
        for (const auto b : in.first(sizeof(T)))
            bits = static_cast<decltype(bits)>((bits << 8) | std::to_integer<unsigned char>(b));
        in = in.subspan(sizeof(T));
        result = std::bit_cast<T>(bits);
        return true;
    }
    bool text(std::string& s, std::size_t cap) {
        std::uint16_t n{};
        if (!take(n) || !n || n > cap || in.size() < n) return false;
        s.assign(reinterpret_cast<const char*>(in.data()), n);
        in = in.subspan(n);
        return true;
    }
};

bool date(std::int64_t ms) {
    // Four decimal year digits in the world advancement file.
    return ms >= -62135596800000ll && ms <= 253402300799999ll;
}
} // namespace

const KnowledgeData& Knowledge::data() const noexcept {
    static const KnowledgeData empty{};
    return state_ ? state_->data : empty;
}

std::span<const std::byte> Knowledge::bytes() const noexcept {
    return state_ ? std::span<const std::byte>(state_->bytes) : std::span<const std::byte>{};
}

std::optional<Knowledge> Knowledge::make(KnowledgeData data) {
    if (data.recipes.size() > max_entries || data.advancements.size() > max_entries) return {};
    unsigned settings = 0;
    for (unsigned i = 0; i < 8; ++i) settings |= unsigned(data.settings[i]) << i;
    if (!settings && data.recipes.empty() && data.advancements.empty()) return Knowledge{};
    Encoder w;
    w.put(1, 1);
    w.put(settings, 1);
    w.put(data.recipes.size(), 4);
    for (const auto& [id, highlight] : data.recipes) {
        if (!valid_storage_id(id)) return {};
        w.text(id);
        w.put(highlight, 1);
        if (w.out.size() > max_bytes) return {};
    }
    w.put(data.advancements.size(), 4);
    auto remaining = max_entries;
    for (const auto& [id, criteria] : data.advancements) {
        if (!valid_storage_id(id) || criteria.empty() || criteria.size() > remaining) return {};
        remaining -= criteria.size();
        w.text(id);
        w.put(criteria.size(), 4);
        for (const auto& [name, ms] : criteria) {
            if (!valid_criterion(name) || !date(ms)) return {};
            w.text(name);
            w.put(std::bit_cast<std::uint64_t>(ms), 8);
            if (w.out.size() > max_bytes) return {};
        }
    }
    if (w.out.size() > max_bytes) return {};
    Knowledge result;
    result.state_ = std::make_shared<const State>(std::move(data), std::move(w.out));
    return result;
}

std::optional<Knowledge> Knowledge::read(std::span<const std::byte> bytes) {
    if (bytes.empty()) return Knowledge{};
    if (bytes.size() > max_bytes) return {};
    Decoder r{bytes};
    KnowledgeData data;
    std::uint8_t version{}, settings{};
    std::uint32_t count{};
    if (!r.take(version) || version != 1 || !r.take(settings) || !r.take(count) || count > max_entries) return {};
    for (unsigned i = 0; i < 8; ++i) data.settings[i] = (settings & (1u << i)) != 0;
    for (unsigned i = 0; i < count; ++i) {
        std::string id;
        std::uint8_t flag{};
        if (!r.text(id, max_storage_id_bytes) || !valid_storage_id(id) || !r.take(flag) || flag > 1 ||
            (!data.recipes.empty() && data.recipes.rbegin()->first >= id)) return {};
        data.recipes.emplace_hint(data.recipes.end(), std::move(id), flag != 0);
    }
    if (!r.take(count) || count > max_entries || (!settings && data.recipes.empty() && !count)) return {};
    auto remaining = max_entries;
    for (unsigned i = 0; i < count; ++i) {
        std::string id;
        std::uint32_t n{};
        if (!r.text(id, max_storage_id_bytes) || !valid_storage_id(id) || !r.take(n) || !n || n > remaining ||
            (!data.advancements.empty() && data.advancements.rbegin()->first >= id)) return {};
        remaining -= n;
        auto& criteria = data.advancements[std::move(id)];
        for (unsigned j = 0; j < n; ++j) {
            std::string key;
            std::int64_t stamp{};
            if (!r.text(key, max_criterion_bytes) || !valid_criterion(key) || !r.take(stamp) || !date(stamp) ||
                (!criteria.empty() && criteria.rbegin()->first >= key)) return {};
            criteria.emplace_hint(criteria.end(), std::move(key), stamp);
        }
    }
    if (!r.in.empty()) return {};
    Knowledge value;
    value.state_ = std::make_shared<const State>(std::move(data), std::vector(bytes.begin(), bytes.end()));
    return value;
}
} // namespace circuit::contracts
