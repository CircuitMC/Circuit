// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay::detail {

// Points that a landing costs a creature, before armor and effects: the
// attributes of the creature and the block that takes the fall decide.
// `spared` is what Jump Boost adds to the safe distance.
[[nodiscard]] double creature_fall(RuleContext&, const Entity&, double distance, double spared);
// The tip of a dripstone that a fall can end on.
[[nodiscard]] bool spike(BlockState);

} // namespace circuit::gameplay::detail
