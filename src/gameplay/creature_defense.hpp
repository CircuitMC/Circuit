// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "blast_impact.hpp"
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// A hit is previewed on a copy before drops and motion are published.
// Store just the defense selected for that hit, never a reference to a
// stack, player or projectile that may disappear during publication.
struct CreatureDefense {
    float protection{};
    bool immune{}, ignore_resistance{}, bypass_wolf{};
    std::optional<bool> armor;
    damage::Change armor_adjustment{};
    [[nodiscard]] float reduce(const Entity& target, float amount) const noexcept;
};

[[nodiscard]] CreatureDefense melee_defense(const GameData*, const Entity&, damage::Change armor_adjustment = {}, bool smash = false,
                                             bool reflected = false);
[[nodiscard]] CreatureDefense contact_defense(const GameData*, const Entity&, contracts::TraceKind, std::uint32_t);
// The share of a blast's push that enchanted equipment takes away.
[[nodiscard]] double blast_footing(const GameData*, const Entity&);
[[nodiscard]] CreatureDefense impact_defense(RuleContext&, const Entity&, const Entity& source,
                                             contracts::PlayerKey owner, BlastImpact blast);

} // namespace circuit::gameplay::detail
