// SPDX-License-Identifier: AGPL-3.0-only
#include "item_consumption.hpp"
#include "consumption_actions.hpp"
#include <circuit/contracts/instrument.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::server::item_consumption {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;
using contracts::ItemStack;
namespace food = gameplay::food;
namespace items = gameplay::items;

std::optional<Bytes> preset(const ComponentCodec& codec, const food::Consumable& item, bool actions) {
    auto fields = Tag::compound();
    if (item.ticks != 32) fields.set("consume_seconds", Tag::float_(static_cast<float>(item.ticks) / 20.0f));
    if (item.drink()) {
        fields.set("animation", Tag::string("drink"));
        fields.set("sound", Tag::string(item.sound == food::Sound::honey_drink ?
            "minecraft:item.honey_bottle.drink" : "minecraft:entity.generic.drink"));
        fields.set("has_consume_particles", Tag::boolean(false));
    }
    if (actions) add_defaults(fields, item);
    auto raw = codec.from_save(codec.type_id("consumable").value(), fields, effect_names());
    if (!raw) return {};
    return std::move(*raw);
}

bool settings(food::Use& result, std::int32_t protocol, const Bytes& raw) {
    Reader reader(raw);
    const auto seconds = reader.f32();
    const auto animation = reader.varint();
    if (!seconds || !std::isfinite(*seconds) || *seconds < 0 || !animation || *animation < 0 || *animation > 10)
        return false;
    auto rest = reader.rest();
    const auto sound = contracts::item_sound(protocol, rest);
    if (!sound) return false;
    Reader tail(rest);
    const auto particles = tail.u8();
    const auto effects = tail.varint();
    // project_actions has checked the complete action payload. A plain
    // preset must end directly after its zero-length list.
    if (!particles || *particles > 1 || !effects || *effects < 0 ||
        static_cast<std::size_t>(*effects) != result.actions.size() || (!*effects && tail.remaining())) return false;
    const auto ticks = *seconds * 20.f;
    result.ticks = ticks >= static_cast<float>(INT32_MAX) ? INT32_MAX : static_cast<std::int32_t>(ticks);
    result.animation = static_cast<std::uint8_t>(*animation);
    result.sound.assign(sound->bytes.begin(), sound->bytes.end());
    result.particles = *particles != 0;
    return true;
}

std::optional<ItemStack> remainder(const ComponentCodec& codec, const ComponentContext& context, const Bytes& bytes) {
    Reader reader(bytes);
    const auto count = reader.varint();
    const auto wire_id = reader.varint();
    if (!count || *count <= 0 || *count > contracts::max_stack_size || !wire_id) return {};
    const auto name = ContentTables::for_protocol(codec.protocol())->item_name(*wire_id);
    if (!name) return {};
    const auto item = items::by_name(*name);
    const auto patch = codec.read(reader, context);
    if (!item || !patch || reader.remaining()) return {};
    ItemStack stack{*item, static_cast<std::uint8_t>(*count), 0, patch->rest};
    if (!items::assign_damage(stack, codec.protocol(), patch->damage) || stack.count > items::max_stack(stack)) return {};
    return stack;
}
} // namespace

std::optional<Bytes> default_value(std::uint16_t item, std::string_view key, std::int32_t protocol) {
    const auto* base = food::of(item);
    if (!base) return {};
    if (key == "food" && base->food())
        return Writer{}.varint(base->nutrition).f32(base->saturation()).boolean(base->always).take();
    if (key != "consumable") return {};
    const auto* codec = ComponentCodec::for_protocol(protocol);
    return codec ? preset(*codec, *base, true) : std::nullopt;
}

std::optional<Tag> argument(std::string_view key, const Tag& raw) {
    if (raw.type() != TagType::compound) return {};
    auto result = Tag::compound();
    if (key == "food") {
        const auto points = integer(raw.find("nutrition"));
        const auto* amount = raw.find("saturation");
        if (!points || *points < 0 || !amount) return {};
        // A finite Double can round to an infinite Float. Both releases
        // save that exact Float, including when commands examine it again.
        const auto saturation = amount->type() == TagType::float_ && std::isinf(amount->real())
            ? std::optional<float>{static_cast<float>(amount->real())} : number(*amount);
        if (!saturation) return {};
        result.set("nutrition", Tag::int_(*points));
        // Both command parsers canonicalize a literal -0f before saving.
        result.set("saturation", Tag::float_(*saturation == 0 ? 0.f : *saturation));
    } else {
        if (const auto* duration = raw.find("consume_seconds")) {
            const auto seconds = number(*duration);
            if (!seconds) return {};
            result.set("consume_seconds", Tag::float_(*seconds));
        }
        if (const auto* name = raw.find("animation")) result.set("animation", *name);
        if (const auto* event = raw.find("sound")) {
            auto sound = *event;
            if (const auto* distance = sound.find("range")) {
                const auto range = number(*distance);
                if (!range) return {};
                sound.set("range", Tag::float_(*range));
            }
            result.set("sound", std::move(sound));
        }
        if (const auto* actions = raw.find("on_consume_effects")) {
            auto fields = action_fields(*actions);
            if (!fields) return {};
            result.set("on_consume_effects", std::move(*fields));
        }
    }
    const auto flag = key == "food" ? "can_always_eat" : "has_consume_particles";
    if (const auto* field = raw.find(flag)) {
        const auto value = integer(field);
        if (!value) return {};
        result.set(flag, Tag::boolean(static_cast<std::uint8_t>(*value) != 0));
    }
    return result;
}

std::optional<food::Use> resolve(const ComponentCodec& codec, const ComponentContext& context, const ItemStack& stack) {
    if (stack.empty() || !items::valid_damage(stack)) return {};
    const auto& patch = stack.components;
    if (!patch.empty() && patch.protocol() != codec.protocol()) return {};
    const auto* base = food::of(stack.item);
    food::Use result;
    result.modified = food::modified(patch);
    if (base) {
        result.food = base->food();
        result.nutrition = base->nutrition;
        result.saturation = base->saturation();
        result.always = base->always;
        result.effects = base->effects;
        result.special = base->special;
        if (const auto item = food::remainder(stack.item)) result.remainder = {*item, 1};
    }
    for (const auto type : patch.removed()) {
        const auto key = codec.type_name(type);
        if (key == "consumable") return {};
        if (key == "food") {
            result.food = false;
            result.always = false;
            result.nutrition = 0;
            result.saturation = 0;
        }
        if (key == "use_remainder") result.remainder = {};
    }
    for (const auto& field : patch.added()) {
        const auto key = codec.type_name(field.type);
        if (key != "food" && key != "consumable" && key != "use_remainder") continue;
        if (codec.canonical_value(field.type, field.value, context) != field.value) return {};
        if (key == "use_remainder") {
            auto stack_left = remainder(codec, context, field.value);
            if (!stack_left) return {};
            result.remainder = std::move(*stack_left);
        } else if (key == "food") {
            const auto fields = codec.to_save(field.type, field.value, context);
            if (!fields) return {};
            result.food = true;
            result.nutrition = static_cast<std::int32_t>(fields->find("nutrition")->integer());
            result.saturation = static_cast<float>(fields->find("saturation")->real());
            result.always = fields->find("can_always_eat") != nullptr;
            if (!std::isfinite(result.saturation)) return {};
        } else {
            if (!project_actions(result, codec, context, field) ||
                !settings(result, codec.protocol(), field.value)) return {};
            result.effects = {};
            using enum food::Special;
            if (result.special == clear_effects || result.special == remove_poison || result.special == teleport)
                result.special = none;
        }
    }
    if (result.sound.empty()) {
        if (!base) return {};
        const auto bytes = preset(codec, *base, false);
        if (!bytes || !settings(result, codec.protocol(), *bytes)) return {};
    }
    return result;
}
} // namespace circuit::server::item_consumption
