// SPDX-License-Identifier: AGPL-3.0-only
#include "item_consumption.hpp"
#include "consumption_actions.hpp"
#include "consumption.hpp"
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

// Both protocols run stack components before the consumable actions.
// A patch records additions by id, not in the order they were entered.
// Two nonempty additions can therefore have an ambiguous order. An
// unchanged ominous bottle's default always follows the added levels.
bool stack_effects(food::Use& result, const ComponentCodec& codec, const ComponentContext& context,
                   const contracts::ComponentPatch& patch, const ComponentCodec::PotionContents& potion) {
    namespace effects = gameplay::effects;
    namespace potions = gameplay::potions;
    bool stew = false;
    bool omen = result.special == food::Special::ominous;
    bool custom_omen = false;
    int amplifier{};
    float scale = 1.f;
    for (const auto type : patch.removed())
        if (codec.type_name(type) == "ominous_bottle_amplifier") omen = false;
    for (const auto& field : patch.added()) {
        const auto key = codec.type_name(field.type);
        if (key != "suspicious_stew_effects" && key != "ominous_bottle_amplifier" && key != "potion_duration_scale")
            continue;
        if (codec.canonical_value(field.type, field.value, context) != field.value) return false;
        if (key == "suspicious_stew_effects") stew = true;
        else if (key == "ominous_bottle_amplifier") {
            Reader reader(field.value);
            const auto value = reader.varint();
            if (!value || *value < 0 || *value > 4 || reader.remaining()) return false;
            amplifier = *value;
            custom_omen = !omen || amplifier != 0;
            omen = true;
        } else {
            Reader reader(field.value);
            const auto value = reader.f32();
            if (!value || !std::isfinite(*value) || *value < 0 || reader.remaining()) return false;
            scale = *value;
        }
    }

    auto& levels = result.component_effects.emplace().effects;
    if (potion.potion || !potion.effects.empty()) {
        if (const auto base = potion.potion) {
            if (*base >= potions::names().size()) return false;
            for (const auto& effect : potions::effects(*base)) {
                const auto id = effects::id(effect.effect);
                if (!id || !append_item_effect(levels, {*id, effect.amplifier, effect.duration}, true)) return false;
            }
        }
        for (const auto& effect : potion.effects) {
            if (effect.effect < 0 || effect.effect >= static_cast<int>(effects::count) ||
                effect.amplifier < 0 || effect.amplifier > 255) return false;
            levels.emplace_back(static_cast<std::uint8_t>(effect.effect), effects::Level{
                effect.amplifier, effect.duration, effect.ambient, effect.particles, effect.icon});
        }
        for (auto& [id, level] : levels) {
            if (effects::instant(id)) {
                result.instant_potion = true;
                level.duration = 1;
            } else if (codec.protocol() == 772 && level.duration != effects::infinite && level.duration != 0) {
                // A drink truncates the scaled Float. Zero and infinity
                // keep their meanings. All other durations get at least
                // one tick, even with a scale of zero.
                const auto ticks = static_cast<float>(level.duration) * scale;
                level.duration = ticks >= 0x1p31f ? std::numeric_limits<std::int32_t>::max() :
                    ticks < 1.f ? 1 : static_cast<std::int32_t>(ticks);
            }
        }
    }
    if (stew) {
        const auto rows = codec.stew_effects_of(patch);
        if (!rows.empty() && !levels.empty()) return false;
        for (const auto& effect : rows) {
            if (effect.effect < 0 || effect.effect >= static_cast<int>(effects::count)) return false;
            levels.emplace_back(static_cast<std::uint8_t>(effect.effect), effects::Level{0, effect.duration});
        }
    }
    if (omen) {
        if (custom_omen && !levels.empty()) return false;
        levels.emplace_back(effects::id("bad_omen").value(), effects::Level{amplifier, 120000, false, false, true});
    }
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
    if (key == "death_protection") {
        if (item != items::totem_of_undying) return {};
        const auto* codec = ComponentCodec::for_protocol(protocol);
        if (!codec) return {};
        const auto type = codec->type_id(key);
        if (!type) return {};
        const auto defaults = food::totem();
        auto clear = Tag::compound();
        clear.set("type", Tag::string("minecraft:clear_all_effects"));
        auto grant = Tag::compound();
        grant.set("type", Tag::string("minecraft:apply_effects"));
        auto entries = Tag::list(TagType::compound);
        for (const auto& [id, value] : std::get<food::ApplyEffects>(defaults.at(1)).effects) {
            auto level = Tag::compound();
            level.set("id", Tag::string("minecraft:" + std::string(gameplay::effects::names()[id])));
            level.set("duration", Tag::int_(value.duration));
            level.set("amplifier", Tag::byte(static_cast<std::int8_t>(value.amplifier)));
            entries.push(std::move(level));
        }
        grant.set("effects", std::move(entries));
        auto actions = Tag::list(TagType::compound);
        actions.push(std::move(clear));
        actions.push(std::move(grant));
        auto fields = Tag::compound();
        fields.set("death_effects", std::move(actions));
        if (auto bytes = codec->from_save(*type, fields, effect_names())) return std::move(*bytes);
        return {};
    }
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
    if (key == "death_protection") {
        if (const auto* actions = raw.find("death_effects")) {
            auto fields = action_fields(*actions);
            if (!fields) return {};
            result.set("death_effects", std::move(*fields));
        }
        return result;
    }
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

std::optional<std::vector<food::Action>> protection(const ComponentCodec& codec, const ComponentContext& context,
                                                    const ItemStack& stack) {
    if (stack.empty() || !items::valid_damage(stack)) return {};
    const auto& patch = stack.components;
    if (!patch.empty()) {
        if (patch.protocol() != codec.protocol()) return {};
        const auto type = codec.type_id("death_protection");
        if (!type || std::ranges::binary_search(patch.removed(), *type)) return {};
        for (const auto& field : patch.added()) {
            if (field.type != *type) continue;
            std::vector<food::Action> result;
            if (!project_actions(result, codec, context, field)) return {};
            return result;
        }
    }
    if (stack.item == items::totem_of_undying) return food::totem();
    return {};
}

std::optional<food::Use> resolve(const ComponentCodec& codec, const ComponentContext& context, const ItemStack& stack) {
    if (stack.empty() || !items::valid_damage(stack)) return {};
    const auto& patch = stack.components;
    if (!patch.empty() && patch.protocol() != codec.protocol()) return {};
    const auto* base = food::of(stack.item);
    food::Use result;
    const auto potion = codec.potion_contents_of(patch, ComponentCodec::PotionUse::drink);
    if (!potion) return {};
    // Only signed or omitted drink durations need the new path. Positive
    // durations keep tag 57 and its historical projection unchanged.
    result.modified = food::modified(stack) || (base && base->special == food::Special::potion &&
        std::ranges::any_of(potion->effects, [](const auto& effect) { return effect.duration <= 0; }));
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
            if (!project_actions(result.actions, codec, context, field) ||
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
    if (result.modified && !stack_effects(result, codec, context, patch, *potion)) return {};
    return result;
}
} // namespace circuit::server::item_consumption
