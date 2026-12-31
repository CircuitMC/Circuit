// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/physics.hpp>
#include <vector>

namespace circuit::gameplay::physics {

// A state's collision boxes at a position, in block coordinates. Bamboo and
// pointed dripstone stand shifted in x and z by their position; the block
// registry's boxes are those of the block at 0, 0. Rule sets before
// portal_rules keep the registry's boxes everywhere.
[[nodiscard]] std::span<const registry::Box> collision_boxes(BlockState s, contracts::BlockPos pos, const contracts::VersionBundle& bundle);

// What a player's look meets of a block, at a position: the official 1.21.8
// server (the probe blocks/outlines), and the same in 1.21.4 wherever that
// was measured. The boxes lie in `room`.
[[nodiscard]] std::span<const registry::Box> outline_boxes(BlockState s, contracts::BlockPos pos, const contracts::VersionBundle& bundle, std::vector<registry::Box>& room);

} // namespace circuit::gameplay::physics
