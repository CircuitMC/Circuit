// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {
// Structure generation owns the placement stream. One child stream
// prepares equipment before the owning column allocates identities.
[[nodiscard]] Entity ruin_resident(contracts::Vec3 feet, LevelRandom& random,
                                    const contracts::VersionBundle& bundle);
} // namespace circuit::gameplay
