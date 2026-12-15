// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/food.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/potions.hpp>
#include <circuit/protocol/components.hpp>
#include <algorithm>

namespace circuit::server {

// Protocol-specific item components are decoded at the server boundary.
// Both the rules and the presentation need effects in component order.
inline gameplay::GameData::ItemEffects consumed_effects(const protocol::ComponentCodec& codec,
                                                       const contracts::ItemStack& stack) {
    using namespace gameplay;
    GameData::ItemEffects levels;
    const auto* consumable = food::of(stack.item);
    if (!consumable) return levels;
    const auto& patch = stack.components;
    const auto add = [&](const protocol::ComponentCodec::ItemEffect& e) {
        if (e.effect < 0 || e.effect >= static_cast<int>(effects::count) || e.amplifier < 0 || e.amplifier > 255) return;
        const auto id = static_cast<std::uint8_t>(e.effect);
        const bool instant = consumable->special == food::Special::potion && effects::instant(id);
        if (!instant && (!e.duration || e.duration < effects::infinite)) return;
        levels.emplace_back(id, effects::Level{e.amplifier, instant ? 1 : e.duration, e.ambient, e.particles, e.icon});
    };
    if (consumable->special == food::Special::stew)
        for (const auto& e : codec.stew_effects_of(patch)) add(e);
    if (consumable->special == food::Special::potion) {
        if (const auto potion = codec.potion_of(patch))
            for (const auto& e : potions::effects(*potion))
                if (const auto id = effects::id(e.effect)) add({*id, e.amplifier, e.duration});
        for (const auto& e : codec.potion_effects_of(patch)) add(e);
    }
    if (consumable->special == food::Special::ominous) {
        const auto amplifier = std::clamp(codec.varint_of(patch, "ominous_bottle_amplifier").value_or(0), 0, 4);
        add({effects::id("bad_omen").value(), amplifier, 120000, false, false, true});
    }
    return levels;
}

} // namespace circuit::server
