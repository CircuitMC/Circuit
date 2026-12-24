// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "hostile.hpp"
#include <circuit/gameplay/context.hpp>
#include <optional>

// The creature a monster is after, in place of a player.
// Which kinds look for which comes from pairs that stood six blocks apart
// for 400 ticks on both official servers. Who turns on whatever hurt it
// comes from single wounds in the name of ten kinds on both.
namespace circuit::gameplay::detail::targets {

// A wound in the name of a creature turns the victim on it, away from a
// player it was after. The source is a body or what a body threw.
void provoke(RuleContext&, Entity& victim, const Entity& source);

// The turn of an undead, a spider, a creeper or an endermite after
// sense_hostile; the others have hunt_ground_mob. Returns where to walk. A blow or a shot may
// append entities, so no reference into the table survives the call.
[[nodiscard]] std::optional<contracts::Vec3> hunt(RuleContext&, Entity&, const HostileProfile&);

} // namespace circuit::gameplay::detail::targets
