// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ground_walk.hpp"

// Zombies and husks beat at a wooden door on their way until it
// falls. The trip of the creature keeps the door and the time.
namespace circuit::gameplay::detail::door_breaking {

// Starts when a closed door stops the creature, whose feet are at `feet`.
void meet(RuleContext&, Entity&, contracts::Vec3 feet);
// One turn at the door, before the walk. Its fall can append entities.
void turn(RuleContext&, contracts::EntityId, const GroundWalker&, bool able, std::optional<contracts::Vec3> target);
// Leaves the door: its cracks go.
void leave(RuleContext&, Entity&);

} // namespace circuit::gameplay::detail::door_breaking
