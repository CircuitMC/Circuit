// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "hostile.hpp"
#include <circuit/gameplay/context.hpp>
#include <optional>

// The creature an undead or an endermite is after, in place of a player.
// Which kinds look for which comes from pairs that stood six blocks apart
// for 400 ticks on both official servers. That each of them turns on whatever
// hurt it comes from single wounds in the name of ten kinds on 1.21.8 only.
namespace circuit::gameplay::detail::targets {

// A wound in the name of a creature turns the victim on it, away from a
// player it was after. The source is a body or what a body threw.
void provoke(Entity& victim, const Entity& source);

// The turn after sense_hostile. Returns where to walk. A blow or a shot may
// append entities, so no reference into the table survives the call.
[[nodiscard]] std::optional<contracts::Vec3> hunt(RuleContext&, Entity&, const HostileProfile&);

} // namespace circuit::gameplay::detail::targets
