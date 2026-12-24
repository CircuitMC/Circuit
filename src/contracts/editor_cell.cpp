// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/editor_cell.hpp>
#include <circuit/contracts/text.hpp>
#include <bit>
#include <type_traits>

namespace circuit::contracts::editor {
namespace {
bool text(std::string_view s) noexcept { return utf16_length(s, max_text).has_value(); }

struct Output {
    std::vector<std::byte> bytes;
    template <class T> bool operator()(const T& n) {
        if constexpr (std::is_same_v<T, std::string>) {
            (*this)(static_cast<std::uint32_t>(n.size()));
            for (const unsigned char c : n) bytes.push_back(static_cast<std::byte>(c));
        } else if constexpr (std::is_same_v<T, float>) {
            (*this)(std::bit_cast<std::uint32_t>(n));
        } else if constexpr (std::is_same_v<T, bool> || std::is_enum_v<T>) {
            bytes.push_back(static_cast<std::byte>(n));
        } else {
            const auto u = static_cast<std::make_unsigned_t<T>>(n);
            for (std::size_t i = 0; i < sizeof(T); ++i) bytes.push_back(static_cast<std::byte>(u >> (i * 8)));
        }
        return true;
    }
};

struct Input {
    std::span<const std::byte> bytes;
    template <class T> bool operator()(T& n) {
        if constexpr (std::is_same_v<T, std::string>) {
            std::uint32_t size{};
            if (!(*this)(size) || size > 3 * max_text || size > bytes.size()) return false;
            n.assign(reinterpret_cast<const char*>(bytes.data()), size);
            bytes = bytes.subspan(size);
        } else if constexpr (std::is_same_v<T, float>) {
            std::uint32_t raw{};
            if (!(*this)(raw)) return false;
            n = std::bit_cast<float>(raw);
        } else if constexpr (std::is_same_v<T, bool> || std::is_enum_v<T>) {
            if (bytes.empty()) return false;
            const auto raw = std::to_integer<std::uint8_t>(bytes.front());
            if (std::is_same_v<T, bool> && raw > 1) return false;
            n = static_cast<T>(raw);
            bytes = bytes.subspan(1);
        } else {
            if (bytes.size() < sizeof(T)) return false;
            std::uint64_t raw{};
            for (std::size_t i = 0; i < sizeof(T); ++i) raw |= std::to_integer<std::uint64_t>(bytes[i]) << (i * 8);
            n = static_cast<T>(raw);
            bytes = bytes.subspan(sizeof(T));
        }
        return true;
    }
};

template <class Codec, class S> bool structure(Codec& io, S& s) {
    return io(s.name) && io(s.author) && io(s.metadata) && io(s.offset.x) && io(s.offset.y) && io(s.offset.z) &&
           io(s.size.x) && io(s.size.y) && io(s.size.z) && io(s.mode) && io(s.mirror) && io(s.rotation) &&
           io(s.integrity) && io(s.seed) && io(s.ignore_entities) && io(s.powered) && io(s.show_air) &&
           io(s.show_box) && io(s.strict);
}
template <class Codec, class J> bool jigsaw(Codec& io, J& j) {
    return io(j.name) && io(j.target) && io(j.pool) && io(j.final_state) && io(j.selection) && io(j.placement) && io(j.rollable);
}
} // namespace

bool Structure::valid() const noexcept {
    const auto near = [](std::int32_t v) { return v >= -max_offset && v <= max_offset; };
    // A template from a file can be larger than an edit allows.
    const auto scanned = [](std::int32_t v, std::int32_t limit) { return v >= 0 && v <= limit; };
    if (mode > Mode::data || mirror > Mirror::front_back || rotation > Rotation::counterclockwise_90) return false;
    if (!text(name) || !text(author) || !text(metadata)) return false;
    // A detected offset can lie as far away as the corners.
    const bool edited = near(offset.x) && near(offset.y) && near(offset.z);
    const bool found = offset.x >= -80 && offset.x <= 80 && offset.z >= -80 && offset.z <= 80 && offset.y > -4096 && offset.y < 4096;
    return (edited || found) && scanned(size.x, 4096) && scanned(size.z, 4096) && scanned(size.y, 4096);
}

bool Structure::operator==(const Structure& b) const noexcept {
    return name == b.name && author == b.author && metadata == b.metadata && offset == b.offset && size == b.size &&
           mode == b.mode && mirror == b.mirror && rotation == b.rotation &&
           std::bit_cast<std::uint32_t>(integrity) == std::bit_cast<std::uint32_t>(b.integrity) && seed == b.seed &&
           ignore_entities == b.ignore_entities && powered == b.powered && show_air == b.show_air &&
           show_box == b.show_box && strict == b.strict;
}

bool Jigsaw::valid() const noexcept {
    const auto full = [](const std::string& s) {
        const auto known = resource_name(s);
        return known && *known == s && text(s);
    };
    return full(name) && full(target) && full(pool) && text(final_state);
}

bool Record::valid() const noexcept {
    if (const auto* s = structure()) return s->valid();
    if (const auto* j = jigsaw()) return j->valid();
    return false;
}

std::vector<std::byte> encode(const Record& record) {
    Output io;
    if (const auto* s = record.structure()) {
        io(std::uint8_t{0});
        structure(io, *s);
    } else if (const auto* j = record.jigsaw()) {
        io(std::uint8_t{1});
        jigsaw(io, *j);
    }
    return std::move(io.bytes);
}

std::optional<Record> decode(std::span<const std::byte> bytes) {
    Input io{bytes};
    std::uint8_t kind{};
    if (!io(kind)) return {};
    Record result;
    if (kind == 0) {
        Structure s;
        if (!structure(io, s)) return {};
        result = Record(std::move(s));
    } else if (kind == 1) {
        Jigsaw j;
        if (!jigsaw(io, j)) return {};
        result = Record(std::move(j));
    }
    if (!io.bytes.empty() || !result.valid()) return {};
    return result;
}

std::optional<std::string> resource_name(std::string_view text) {
    const auto colon = text.find(':');
    const auto space = colon == text.npos ? std::string_view{} : text.substr(0, colon);
    const auto path = colon == text.npos ? text : text.substr(colon + 1);
    const auto plain = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    };
    for (const char c : space) if (!plain(c)) return {};
    for (const char c : path) if (!plain(c) && c != '/') return {};
    return std::string(space.empty() ? "minecraft" : space) + ':' + std::string(path);
}

bool file_name(std::string_view name) noexcept {
    const auto colon = name.find(':');
    if (colon == name.npos || colon == 0) return false;
    const auto part = [](std::string_view s) { return !s.empty() && s != "." && s != ".."; };
    if (!part(name.substr(0, colon))) return false;
    auto path = name.substr(colon + 1);
    for (;;) {
        const auto slash = path.find('/');
        if (!part(path.substr(0, slash))) return false;
        if (slash == path.npos) return true;
        path.remove_prefix(slash + 1);
    }
}

bool short_name(std::string_view name) noexcept {
    constexpr std::size_t longest = 255;
    std::size_t part{};
    for (const char c : name) {
        part = c == ':' || c == '/' ? 0 : part + 1;
        if (part > longest) return false;
    }
    return part + 4 <= longest;
}
} // namespace circuit::contracts::editor
