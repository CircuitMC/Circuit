// SPDX-License-Identifier: AGPL-3.0-only
#include "splash_effects.hpp"
#include "consumption.hpp"
#include "potion_color.hpp"
#include <circuit/contracts/instrument.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::server {

std::optional<gameplay::GameData::SplashEffects> splash_effects(
    const protocol::ComponentCodec& codec, const contracts::ItemStack& stack) {
    if (stack.item != gameplay::items::splash_potion) return {};
    return thrown_effects(codec, stack, false);
}

std::optional<gameplay::GameData::SplashEffects> thrown_effects(
    const protocol::ComponentCodec& codec, const contracts::ItemStack& stack, bool lingering) {
    using namespace gameplay;
    const bool flask = stack.item == items::lingering_potion;
    if ((!flask && stack.item != items::splash_potion) || stack.count != 1 || stack.damage ||
        (codec.protocol() == 769 && flask != lingering)) return {};
    const auto parts = items::split_damage(stack);
    if (!parts) return {};
    const auto& patch = parts->rest;
    float scale = flask && codec.protocol() == 772 ? .25f : 1.f;
    std::vector<contracts::ComponentPatch::Added> dose;
    if (!patch.empty()) {
        if (patch.protocol() != codec.protocol()) return {};
        const bool removed = contracts::removes_use_cooldown(patch);
        if (patch.removed().size() != static_cast<std::size_t>(removed)) return {};
        for (const auto& part : patch.added()) {
            const auto name = codec.type_name(part.type);
            if (name == "potion_contents") {
                if (lingering) dose.push_back(part);
                continue;
            }
            if (name == "potion_duration_scale" && codec.protocol() == 772) {
                protocol::Reader reader(part.value);
                const auto value = reader.f32();
                if (!value || reader.remaining() || !std::isfinite(*value) || *value < 0) return {};
                scale = *value;
                continue;
            }
            // The use timer belongs to the thrower. Validate the complete
            // component but keep it out of the resulting effects and color.
            if (name == "use_cooldown") {
                if (removed) return {};
            } else if (name != "custom_data" && name != "custom_name") return {};
            if (name == "custom_data" && (part.value.empty() || part.value.front() != std::byte{10})) return {};
            const auto canonical = codec.canonical_value(part.type, part.value, {});
            if (!canonical || *canonical != part.value) return {};
        }
    }

    const auto contents = codec.potion_contents_of(patch);
    if (!contents) return {};
    GameData::SplashEffects result;
    if (contents->potion) {
        if (*contents->potion >= potions::names().size()) return {};
        result.water = potions::names()[*contents->potion] == "minecraft:water" && contents->effects.empty();
        for (const auto& e : potions::effects(*contents->potion)) {
            const auto id = effects::id(e.effect);
            if (!id || !append_item_effect(result.effects, {*id, e.amplifier, e.duration}, true)) return {};
            // The break event follows the preset. Custom instant effects
            // still act immediately with an ordinary splash event.
            if (effects::instant(*id)) result.instant = true;
        }
    }
    // The older potion cloud divides only its preset. Custom effects
    // retain their full duration, including a zero-duration contact.
    if (lingering && codec.protocol() == 769) {
        for (auto& [id, effect] : result.effects)
            if (!effects::instant(id) && effect.duration > 0) effect.duration = std::max(1, effect.duration / 4);
    }
    for (auto e : contents->effects) {
        // A cloud keeps a custom duration of zero for each contact. An
        // effect that is already over is not given.
        const bool contact = lingering && e.duration == 0;
        if (!contact && (!e.duration || e.duration < effects::infinite) && !effects::instant(static_cast<std::uint8_t>(e.effect))) continue;
        if (contact) e.duration = 1;
        if (!append_item_effect(result.effects, e, true)) return {};
        if (contact && !effects::instant(result.effects.back().first)) result.effects.back().second.duration = 0;
    }
    const auto color = contents->color ? contents->color : mixed_potion_color(result.effects);
    if (!color) return {};
    result.color = std::bit_cast<std::uint32_t>(*color);
    if (lingering && !result.effects.empty()) {
        if (dose.empty()) return {};
        if (codec.protocol() == 772 && scale != .25f) {
            const auto multiplier = codec.type_id("potion_duration_scale");
            if (!multiplier) return {};
            dose.push_back({*multiplier, protocol::Writer{}.f32(scale).take()});
        }
        auto patch = contracts::ComponentPatch::make(codec.protocol(), std::move(dose), {}, {});
        if (patch.empty()) return {};
        result.cloud_item = {items::lingering_potion, 1, 0, std::move(patch)};
    }
    if (scale != 1) {
        for (auto& [id, effect] : result.effects) {
            if (effects::instant(id) || effect.duration <= 0) continue;
            const auto duration = static_cast<float>(effect.duration) * scale;
            if (!std::isfinite(duration) || duration >= 0x1p31f) return {};
            effect.duration = lingering ? std::max(1, static_cast<std::int32_t>(duration))
                                        : static_cast<std::int32_t>(std::round(duration));
        }
        if (!lingering) std::erase_if(result.effects, [](const auto& entry) { return entry.second.duration == 0; });
    }
    return result;
}

} // namespace circuit::server
