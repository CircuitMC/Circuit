// SPDX-License-Identifier: AGPL-3.0-only
#include "food_components.hpp"
#include "food_actions.hpp"
#include "equippable.hpp"
#include <circuit/contracts/instrument.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::protocol::detail {
namespace {
using nbt::Tag;
using nbt::TagType;
constexpr std::string_view animations[]{"none", "eat", "drink", "block", "bow", "spear",
                                        "crossbow", "spyglass", "toot_horn", "brush", "bundle"};
constexpr std::string_view eating = "minecraft:entity.generic.eat";

bool only(const Tag& value, std::initializer_list<std::string_view> keys) {
    if (value.type() != TagType::compound) return false;
    for (const auto& name : value.keys())
        if (std::ranges::find(keys, name) == keys.end()) return false;
    return true;
}

std::optional<bool> flag(const Tag* value, bool fallback) {
    if (!value) return fallback;
    if (value->type() != TagType::byte_ || (value->integer() != 0 && value->integer() != 1)) return {};
    return value->integer() == 1;
}
} // namespace

std::optional<Tag> save_food(std::span<const std::byte> value) {
    Reader in(value);
    const auto nutrition = in.varint();
    const auto saturation = in.f32();
    const auto always = in.u8();
    if (!nutrition || *nutrition < 0 || !saturation || std::isnan(*saturation) || !always || *always > 1 || in.remaining())
        return {};
    auto result = Tag::compound();
    result.set("nutrition", Tag::int_(*nutrition));
    result.set("saturation", Tag::float_(*saturation));
    if (*always) result.set("can_always_eat", Tag::boolean(true));
    return result;
}

std::optional<Bytes> load_food(const Tag& value) {
    if (!only(value, {"nutrition", "saturation", "can_always_eat"})) return {};
    const auto* nutrition = value.find("nutrition");
    const auto* saturation = value.find("saturation");
    const auto always = flag(value.find("can_always_eat"), false);
    if (!nutrition || nutrition->type() != TagType::int_ || nutrition->integer() < 0 ||
        !saturation || saturation->type() != TagType::float_ || std::isnan(saturation->real()) || !always) return {};
    return Writer{}.varint(static_cast<std::int32_t>(nutrition->integer()))
        .f32(static_cast<float>(saturation->real())).boolean(*always).take();
}

std::optional<Tag> save_consumable(std::int32_t protocol, std::span<const std::byte> value,
                                   const ComponentContext& context) {
    Reader in(value);
    const auto seconds = in.f32();
    const auto animation = in.varint();
    if (!seconds || !std::isfinite(*seconds) || *seconds < 0 || !animation || *animation < 0 ||
        static_cast<std::size_t>(*animation) >= std::size(animations)) return {};
    auto rest = in.rest();
    const auto sound = contracts::item_sound(protocol, rest);
    if (!sound) return {};
    Reader tail(rest);
    const auto particles = tail.u8();
    auto effects = save_actions(tail, protocol, context);
    if (!particles || *particles > 1 || !effects || tail.remaining()) return {};
    auto result = Tag::compound();
    if (*seconds != 1.6f) result.set("consume_seconds", Tag::float_(*seconds));
    if (*animation != 1) result.set("animation", Tag::string(std::string(animations[*animation])));
    auto holder = Tag::compound();
    if (!save_item_sound(holder, protocol, *sound)) return {};
    const auto& event = *holder.find("sound_event");
    if (event.type() != TagType::string || event.text() != eating) result.set("sound", event);
    if (!*particles) result.set("has_consume_particles", Tag::boolean(false));
    if (!effects->items().empty()) result.set("on_consume_effects", std::move(*effects));
    return result;
}

std::optional<Bytes> load_consumable(std::int32_t protocol, const Tag& value, const ComponentContext& context) {
    if (!only(value, {"consume_seconds", "animation", "sound", "has_consume_particles", "on_consume_effects"})) return {};
    const auto* seconds = value.find("consume_seconds");
    const auto* animation = value.find("animation");
    const auto* sound = value.find("sound");
    const auto particles = flag(value.find("has_consume_particles"), true);
    const auto* effects = value.find("on_consume_effects");
    if (!particles) return {};
    if (seconds && (seconds->type() != TagType::float_ || !std::isfinite(seconds->real()) || seconds->real() < 0)) return {};
    if (animation && animation->type() != TagType::string) return {};
    const auto action = std::ranges::find(animations, animation ? std::string_view(animation->text()) : "eat");
    if (action == std::end(animations)) return {};
    if (sound && sound->find("range") && sound->find("range")->type() != TagType::float_) return {};
    Writer out;
    out.f32(seconds ? static_cast<float>(seconds->real()) : 1.6f).varint(static_cast<std::int32_t>(action - animations));
    if (!put_item_sound(out, protocol, sound ? *sound : Tag::string(std::string(eating)))) return {};
    if (!load_actions(out.boolean(*particles), protocol, effects, context)) return {};
    return out.take();
}

std::optional<Tag> save_death_protection(std::int32_t protocol, std::span<const std::byte> value,
                                        const ComponentContext& context) {
    Reader in(value);
    auto actions = save_actions(in, protocol, context);
    if (!actions || in.remaining()) return {};
    auto fields = Tag::compound();
    if (!actions->items().empty()) fields.set("death_effects", std::move(*actions));
    return fields;
}

std::optional<Bytes> load_death_protection(std::int32_t protocol, const Tag& fields, const ComponentContext& context) {
    if (!only(fields, {"death_effects"})) return {};
    Writer out;
    if (!load_actions(out, protocol, fields.find("death_effects"), context)) return {};
    return out.take();
}
} // namespace circuit::protocol::detail
