// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/editor_cell.hpp>
#include <circuit/contracts/structure_record.hpp>
#include <circuit/contracts/text.hpp>
#include <bit>
#include <cmath>
#include <type_traits>

namespace circuit::contracts::editor {
namespace {
constexpr std::int32_t max_extent = 4096;

struct Output {
    std::vector<std::byte> bytes;
    template <class T> void put(T n) {
        if constexpr (std::is_same_v<T, double>) put(std::bit_cast<std::uint64_t>(n));
        else {
            const auto u = static_cast<std::make_unsigned_t<T>>(n);
            for (std::size_t i = 0; i < sizeof(T); ++i) bytes.push_back(static_cast<std::byte>(u >> (i * 8)));
        }
    }
    void block(std::span<const std::byte> value) {
        put(static_cast<std::uint32_t>(value.size()));
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
    void pos(BlockPos p) { put(p.x); put(p.y); put(p.z); }
};

struct Input {
    std::span<const std::byte> bytes;
    template <class T> bool get(T& n) {
        if constexpr (std::is_same_v<T, double>) {
            std::uint64_t raw{};
            if (!get(raw)) return false;
            n = std::bit_cast<double>(raw);
        } else {
            if (bytes.size() < sizeof(T)) return false;
            std::uint64_t raw{};
            for (std::size_t i = 0; i < sizeof(T); ++i) raw |= std::to_integer<std::uint64_t>(bytes[i]) << (i * 8);
            n = static_cast<T>(raw);
            bytes = bytes.subspan(sizeof(T));
        }
        return true;
    }
    bool block(std::vector<std::byte>& value) {
        std::uint32_t size{};
        if (!get(size) || size > bytes.size()) return false;
        value.assign(bytes.begin(), bytes.begin() + size);
        bytes = bytes.subspan(size);
        return true;
    }
    bool pos(BlockPos& p) { return get(p.x) && get(p.y) && get(p.z); }
    // A count whose entries take at least `width` bytes each.
    bool count(std::uint32_t& n, std::size_t limit, std::size_t width) {
        return get(n) && n <= limit && n <= bytes.size() / width;
    }
};
} // namespace

std::size_t Template::bytes() const noexcept {
    std::size_t total = 128 + author.size() + cells.size() * sizeof(Cell) + actors.size() * sizeof(Actor);
    for (const auto& p : palettes) total += p.size() * sizeof(std::uint32_t);
    for (const auto& d : data) total += d.bytes().size() + 32;
    for (const auto& a : actors) total += a.data.bytes().size();
    return total;
}

bool Template::valid() const {
    const auto side = [](std::int32_t v) { return v >= 0 && v <= max_extent; };
    if (!side(size.x) || !side(size.y) || !side(size.z) || cells.size() > max_cells || actors.size() > max_actors ||
        palettes.size() > 64 || bytes() > max_bytes || !utf16_length(author, max_text)) return false;
    if (palettes.empty()) return cells.empty() && data.empty();
    const auto states = palettes.front().size();
    if (states > 65535) return false;
    for (const auto& p : palettes) if (p.size() != states) return false;
    std::vector<bool> used(data.size());
    for (const auto& c : cells) {
        if (c.x >= size.x || c.y >= size.y || c.z >= size.z || c.state >= states || c.data > data.size()) return false;
        if (!c.data) continue;
        if (used[c.data - 1]) return false;
        used[c.data - 1] = true;
    }
    for (const bool u : used) if (!u) return false;
    for (const auto& a : actors)
        if (!std::isfinite(a.at.x) || !std::isfinite(a.at.y) || !std::isfinite(a.at.z) || a.data.empty()) return false;
    return true;
}

std::vector<std::byte> encode(const Template& t) {
    Output w;
    w.pos(t.size);
    w.block(std::as_bytes(std::span(t.author)));
    w.put(static_cast<std::uint8_t>(t.palettes.size()));
    w.put(static_cast<std::uint32_t>(t.palettes.empty() ? 0 : t.palettes.front().size()));
    for (const auto& p : t.palettes) for (const auto s : p) w.put(s);
    w.put(static_cast<std::uint32_t>(t.data.size()));
    for (const auto& d : t.data) w.block(d.bytes());
    w.put(static_cast<std::uint32_t>(t.cells.size()));
    for (const auto& c : t.cells) { w.put(c.x); w.put(c.y); w.put(c.z); w.put(c.state); w.put(c.data); }
    w.put(static_cast<std::uint32_t>(t.actors.size()));
    for (const auto& a : t.actors) { w.put(a.at.x); w.put(a.at.y); w.put(a.at.z); w.pos(a.cell); w.block(a.data.bytes()); }
    return std::move(w.bytes);
}

std::optional<Template> decode_template(std::span<const std::byte> bytes) {
    Input r{bytes};
    Template t;
    std::vector<std::byte> text;
    std::uint8_t variants{};
    std::uint32_t states{}, n{};
    if (bytes.size() > 2 * Template::max_bytes || !r.pos(t.size) || !r.block(text) || !r.get(variants) || variants > 64 ||
        !r.count(states, 65535, 4) || (!variants && states)) return {};
    t.author.assign(reinterpret_cast<const char*>(text.data()), text.size());
    t.palettes.resize(variants);
    for (auto& p : t.palettes) {
        p.resize(states);
        for (auto& s : p) if (!r.get(s)) return {};
    }
    if (!r.count(n, Template::max_cells, 4)) return {};
    t.data.reserve(n);
    while (n--) {
        std::vector<std::byte> value;
        if (!r.block(value)) return {};
        t.data.emplace_back(std::move(value));
    }
    if (!r.count(n, Template::max_cells, 12)) return {};
    t.cells.resize(n);
    for (auto& c : t.cells)
        if (!r.get(c.x) || !r.get(c.y) || !r.get(c.z) || !r.get(c.state) || !r.get(c.data)) return {};
    if (!r.count(n, Template::max_actors, 40)) return {};
    t.actors.resize(n);
    for (auto& a : t.actors) {
        std::vector<std::byte> value;
        if (!r.get(a.at.x) || !r.get(a.at.y) || !r.get(a.at.z) || !r.pos(a.cell) || !r.block(value)) return {};
        a.data = Blob(std::move(value));
    }
    if (!r.bytes.empty() || !t.valid()) return {};
    return t;
}

const TemplateLibrary::Entries& TemplateLibrary::entries() const noexcept {
    static const Entries none;
    return entries_ ? *entries_ : none;
}

TemplateHandle TemplateLibrary::find(std::string_view name) const {
    const auto& all = entries();
    const auto it = all.find(name);
    return it == all.end() ? nullptr : it->second.value;
}

bool TemplateLibrary::store(std::string name, TemplateHandle value) {
    if (!value || name.size() > 512 || !file_name(name) || resource_name(name) != name) return false;
    const auto old = find(name);
    const auto size = bytes_ + value->bytes() - (old ? old->bytes() : 0);
    if (size > max_bytes || (!old && entries().size() >= max_templates)) return false;
    auto next = std::make_shared<Entries>(entries());
    const auto hash = Blob(encode(*value)).hash();
    next->insert_or_assign(std::move(name), Entry{std::move(value), hash});
    entries_ = std::move(next);
    bytes_ = size;
    return true;
}

bool TemplateLibrary::writable(std::string_view name) const {
    if (!file_name(name) || !short_name(name)) return false;
    for (auto end = name.find('/'); end != name.npos; end = name.find('/', end + 1))
        if (name.substr(0, end).ends_with(".nbt") && find(name.substr(0, end - 4))) return false;
    const auto below = std::string(name) + ".nbt/";
    const auto next = entries().lower_bound(below);
    return next == entries().end() || !next->first.starts_with(below);
}

bool TemplateLibrary::operator==(const TemplateLibrary& other) const {
    if (entries_ == other.entries_) return true;
    const auto& a = entries();
    const auto& b = other.entries();
    if (a.size() != b.size()) return false;
    for (auto i = a.begin(), j = b.begin(); i != a.end(); ++i, ++j)
        if (i->first != j->first || i->second.hash != j->second.hash ||
            (i->second.value != j->second.value && !(*i->second.value == *j->second.value))) return false;
    return true;
}
} // namespace circuit::contracts::editor
