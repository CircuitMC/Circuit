// SPDX-License-Identifier: AGPL-3.0-only
#include "fireworks.hpp"
#include <algorithm>
#include <array>

namespace circuit::protocol::detail {
namespace {
using nbt::Tag;
using nbt::TagType;
constexpr std::array<std::string_view, 5> shapes{"small_ball", "large_ball", "star", "creeper", "burst"};
constexpr std::size_t max_stars = 256;
constexpr std::size_t max_colors = 1u << 16; // protocol array limit

bool save_colors(Reader& input, Tag& out, const char* key, bool legacy) {
    const auto n = input.varint();
    if (!n || *n < 0 || static_cast<std::size_t>(*n) > std::min(max_colors, input.remaining() / 4)) return false;
    if (*n == 0) return true;
    std::vector<std::int32_t> colors;
    auto list = Tag::list(TagType::int_);
    for (std::int32_t i = 0; i < *n; ++i) {
        const auto color = input.i32();
        if (!color) return false;
        if (legacy) colors.push_back(*color);
        else list.push(Tag::int_(*color));
    }
    out.set(key, legacy ? Tag::int_array(std::move(colors)) : std::move(list));
    return true;
}

std::optional<Tag> save_star(Reader& input, bool legacy) {
    const auto shape = input.varint();
    if (!shape || *shape < 0 || static_cast<std::size_t>(*shape) >= shapes.size()) return {};
    auto out = Tag::compound();
    out.set("shape", Tag::string(std::string(shapes[*shape])));
    if (!save_colors(input, out, "colors", legacy) || !save_colors(input, out, "fade_colors", legacy)) return {};
    const auto trail = input.boolean(), twinkle = input.boolean();
    if (!trail || !twinkle) return {};
    if (*trail) out.set("has_trail", Tag::boolean(true));
    if (*twinkle) out.set("has_twinkle", Tag::boolean(true));
    return out;
}

bool load_colors(const Tag* colors, Writer& output, bool legacy) {
    if (!colors) {
        output.varint(0);
        return true;
    }
    if (legacy) {
        if (colors->type() != TagType::int_array || colors->array().size() > max_colors) return false;
        output.varint(static_cast<std::int32_t>(colors->array().size()));
        for (const auto color : colors->array()) output.i32(static_cast<std::int32_t>(color));
    } else {
        if (colors->type() != TagType::list || colors->items().size() > max_colors ||
            (colors->element() != TagType::int_ && colors->element() != TagType::end)) return false;
        output.varint(static_cast<std::int32_t>(colors->items().size()));
        for (const auto& color : colors->items()) output.i32(static_cast<std::int32_t>(color.integer()));
    }
    return true;
}

bool load_star(const Tag& star, Writer& output, bool legacy) {
    if (star.type() != TagType::compound) return false;
    for (const auto& key : star.keys())
        if (key != "shape" && key != "colors" && key != "fade_colors" && key != "has_trail" && key != "has_twinkle") return false;
    const auto* shape = star.find("shape");
    if (!shape || shape->type() != TagType::string) return false;
    const auto index = std::ranges::find(shapes, shape->text());
    if (index == shapes.end()) return false;
    output.varint(static_cast<std::int32_t>(index - shapes.begin()));
    if (!load_colors(star.find("colors"), output, legacy) || !load_colors(star.find("fade_colors"), output, legacy)) return false;
    for (auto key : {"has_trail", "has_twinkle"}) {
        const auto* flag = star.find(key);
        if (flag && (flag->type() != TagType::byte_ || (flag->integer() != 0 && flag->integer() != 1))) return false;
        output.boolean(flag && flag->integer());
    }
    return true;
}
} // namespace

std::optional<nbt::Tag> save_firework(std::int32_t protocol, std::string_view key, std::span<const std::byte> bytes) {
    const bool legacy = protocol == 769;
    Reader input(bytes);
    auto value = Tag::compound();
    if (key == "firework_explosion") {
        auto star = save_star(input, legacy);
        if (!star) return {};
        value = std::move(*star);
    } else {
        const auto flight = input.varint(), count = input.varint();
        if (!flight || !std::in_range<std::uint8_t>(*flight) || !count || *count < 0 ||
            static_cast<std::size_t>(*count) > max_stars) return {};
        // The save uses a signed Byte for the unsigned network value.
        if (*flight) value.set("flight_duration", Tag::byte(static_cast<std::int8_t>(*flight)));
        auto stars = Tag::list(TagType::compound);
        for (std::int32_t i = 0; i < *count; ++i) {
            auto star = save_star(input, legacy);
            if (!star) return {};
            stars.push(std::move(*star));
        }
        if (*count) value.set("explosions", std::move(stars));
    }
    if (input.remaining()) return {};
    const auto check = load_firework(protocol, key, value);
    if (!check || !std::ranges::equal(*check, bytes)) return {};
    return value;
}

std::optional<Bytes> load_firework(std::int32_t protocol, std::string_view key, const nbt::Tag& value) {
    if (value.type() != TagType::compound) return {};
    Writer output;
    if (key == "firework_explosion") {
        if (!load_star(value, output, protocol == 769)) return {};
    } else {
        for (const auto& name : value.keys())
            if (name != "flight_duration" && name != "explosions") return {};
        const auto* flight = value.find("flight_duration");
        if (flight && flight->type() != TagType::byte_) return {};
        output.varint(flight ? static_cast<std::uint8_t>(flight->integer()) : 0);
        const auto* stars = value.find("explosions");
        if (stars && (stars->type() != TagType::list || stars->items().size() > max_stars ||
            (stars->element() != TagType::compound && stars->element() != TagType::end))) return {};
        output.varint(stars ? static_cast<std::int32_t>(stars->items().size()) : 0);
        if (stars)
            for (const auto& star : stars->items())
                if (!load_star(star, output, protocol == 769)) return {};
    }
    return output.take();
}
} // namespace circuit::protocol::detail
