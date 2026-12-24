// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/command_storage.hpp>
#include <circuit/contracts/stored_placement.hpp>
#include <cstdint>
#include <set>

namespace circuit::contracts {

bool valid_storage_id(std::string_view id) noexcept {
    constexpr std::string_view alphabet = "abcdefghijklmnopqrstuvwxyz0123456789_.-";
    if (id.empty() || id.size() > max_storage_id_bytes) return false;
    const auto colon = id.find(':');
    return colon != 0 && colon != id.npos && colon + 1 < id.size() &&
           id.substr(0, colon).find_first_not_of(alphabet) == id.npos &&
           id.substr(colon + 1).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-/") == id.npos;
}

namespace {
// Replay validation cannot depend on packet handling. Walk the nameless NBT
// payload without building a tree. Require lossless modified UTF-8 so that
// no distinct field names can collapse when the value is opened for editing.
bool valid_text(std::string_view text) {
    bool high = false;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i++]);
        if (lead > 0 && lead < 0x80) {
            if (high) return false;
            continue;
        }
        if (lead < 0xc0 || lead > 0xef) return false;
        const unsigned tail = lead < 0xe0 ? 1 : 2;
        if (text.size() - i < tail) return false;
        unsigned unit = lead & (tail == 1 ? 31 : 15);
        for (unsigned j = 0; j < tail; ++j) {
            const auto b = static_cast<unsigned char>(text[i++]);
            if ((b & 0xc0) != 0x80) return false;
            unit = (unit << 6) | (b & 63);
        }
        if (tail == 1 ? (unit && unit < 0x80) : unit < 0x800) return false;
        if (high != (unit >= 0xdc00 && unit <= 0xdfff)) return false;
        high = unit >= 0xd800 && unit <= 0xdbff;
    }
    return !high;
}

struct Check {
    std::span<const std::byte> rest;
    std::size_t tags{};

    bool take(std::size_t size) {
        if (size > rest.size()) return false;
        rest = rest.subspan(size);
        return true;
    }
    bool number(std::size_t size, std::uint32_t& out) {
        if (size > rest.size()) return false;
        out = 0;
        for (auto b : rest.first(size)) out = (out << 8) | std::to_integer<unsigned>(b);
        return take(size);
    }
    bool text(std::string_view& s) {
        std::uint32_t size;
        if (!number(2, size) || size > rest.size()) return false;
        s = {reinterpret_cast<const char*>(rest.data()), size};
        return valid_text(s) && take(size);
    }
    bool payload(std::uint32_t type, std::size_t depth) {
        if (depth > StorageValue::max_depth || ++tags > StorageValue::max_tags) return false;
        std::uint32_t count, child;
        std::string_view s;
        switch (type) {
        case 1: return take(1);
        case 2: return take(2);
        case 3: case 5: return take(4);
        case 4: case 6: return take(8);
        case 7: case 11: case 12: {
            const std::size_t width = type == 7 ? 1 : type == 11 ? 4 : 8;
            return number(4, count) && count <= rest.size() / width && take(count * width);
        }
        case 8: return text(s);
        case 9:
            if (!number(1, child) || child > 12 || !number(4, count) || count > StorageValue::max_tags - tags)
                return false;
            for (std::uint32_t i = 0; i < count; ++i)
                if (!payload(child, depth + 1)) return false;
            return true;
        case 10: {
            std::set<std::string_view> keys;
            while (number(1, child)) {
                if (!child) return true;
                if (keys.size() >= StorageValue::max_fields || !text(s) || !keys.insert(s).second ||
                    !payload(child, depth + 1)) return false;
            }
            return false;
        }
        default: return false;
        }
    }
};
} // namespace

std::optional<StorageLiteral> StorageLiteral::read(std::span<const std::byte> bytes) {
    if (bytes.size() < 2 || bytes.size() > StorageValue::max_bytes) return {};
    Check check{bytes.subspan(1)};
    if (!check.payload(std::to_integer<unsigned>(bytes.front()), 0) || !check.rest.empty()) return {};
    StorageLiteral result;
    result.data_ = std::make_shared<const std::vector<std::byte>>(bytes.begin(), bytes.end());
    return result;
}

std::optional<StorageValue> StorageValue::read(std::span<const std::byte> bytes) {
    if (bytes.size() < 2 || bytes.size() > max_bytes || bytes.front() != std::byte{10}) return std::nullopt;
    auto rest = bytes.subspan(1);
    auto value = read_payload(rest);
    return rest.empty() ? value : std::nullopt;
}

std::optional<StorageValue> StorageValue::read_payload(std::span<const std::byte>& input) {
    const auto limit = input.size() < max_bytes ? input.size() : max_bytes - 1;
    Check check{input.first(limit)};
    if (!check.payload(10, 0)) return std::nullopt;
    const auto size = limit - check.rest.size();
    StorageValue value;
    if (size > 1) {
        auto data = std::make_shared<std::vector<std::byte>>();
        data->reserve(size + 1);
        data->push_back(std::byte{10});
        data->insert(data->end(), input.begin(), input.begin() + size);
        value.data_ = std::move(data);
    }
    input = input.subspan(size);
    return value;
}

std::span<const std::byte> StorageValue::bytes() const noexcept {
    static constexpr std::byte empty[]{std::byte{10}, std::byte{}};
    return data_ ? std::span<const std::byte>(*data_) : std::span<const std::byte>(empty);
}

} // namespace circuit::contracts
