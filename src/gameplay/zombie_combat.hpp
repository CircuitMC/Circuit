// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "creature_defense.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay::detail {

struct ZombieCombat {
    float damage{3.f}, armor{2.f}, toughness{};
    double knockback_resistance{};
};

// Worn items contribute their modifiers after the first entity turn.
[[nodiscard]] ZombieCombat zombie_combat(const Entity&);

// What part of a push the creature withstands: a worn piece counts for an
// undead one, and a saved attribute for all.
[[nodiscard]] double push_resistance(const Entity&);

// Resolve a hit on a working copy. The caller still needs to reserve any
// drops, apply the impulse and publish the source of the accepted hit.
[[nodiscard]] bool wound_zombie(Entity&, float amount, bool armored, bool from_player, bool bypass = false,
                                bool kill = false, CreatureDefense defense = {});

// Copy the species-specific attack clocks along with the common state.
void provoke_undead(Entity&, contracts::PlayerKey);
void apply_undead_wound(Entity& target, const Entity& next);

} // namespace circuit::gameplay::detail
