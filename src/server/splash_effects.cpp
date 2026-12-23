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
    using namespace gameplay;
    if (stack.item != items::splash_potion || stack.count != 1 || stack.damage) return {};
    const auto parts = items::split_damage(stack);
    if (!parts) return {};
    const auto& patch = parts->rest;
    float scale = 1;
    if (!patch.empty()) {
        if (patch.protocol() != codec.protocol()) return {};
        const bool removed = contracts::removes_use_cooldown(patch);
        if (patch.removed().size() != static_cast<std::size_t>(removed)) return {};
        for (const auto& part : patch.added()) {
            const auto name = codec.type_name(part.type);
            if (name == "potion_contents") continue;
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
    for (const auto& e : contents->effects)
        if (!append_item_effect(result.effects, e, true)) return {};
    const auto color = contents->color ? contents->color : mixed_potion_color(result.effects);
    if (!color) return {};
    result.color = std::bit_cast<std::uint32_t>(*color);
    if (scale != 1) {
        for (auto& [id, effect] : result.effects) {
            if (effects::instant(id)) continue;
            const auto duration = static_cast<float>(effect.duration) * scale;
            if (!std::isfinite(duration) || duration >= 0x1p31f) return {};
            effect.duration = static_cast<std::int32_t>(std::round(duration));
        }
        std::erase_if(result.effects, [](const auto& entry) { return entry.second.duration == 0; });
    }
    return result;
}

} // namespace circuit::server
