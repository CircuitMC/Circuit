// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ground_walk.hpp"
#include <circuit/gameplay/context.hpp>
#include <optional>

namespace circuit::gameplay::detail::egg_raid {

// One turn of a zombie, husk, drowned, zombie villager or zombified piglin
// without a target: it looks for turtle eggs, goes to them and tramples them.
// The result is where to walk.
[[nodiscard]] std::optional<contracts::Vec3> turn(RuleContext&, Entity&);
// A new target ends the visit.
void leave(Entity&);
[[nodiscard]] inline bool going(const Entity& e) noexcept { return e.egg_visit.stage == EggVisit::Stage::going; }
void walk(RuleContext&, Entity&, GroundWalker, float& yaw, contracts::Vec3& velocity);
// It is on the nest and stays there.
[[nodiscard]] inline bool trampling(const Entity& e) noexcept { return e.egg_visit.stage == EggVisit::Stage::trampling; }

} // namespace circuit::gameplay::detail::egg_raid
