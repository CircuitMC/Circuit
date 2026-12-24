// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

// Called from a generated column before it has a live context. The
// structure owns the feet and stream order. Installation assigns the
// runtime ID and UUID without reseeding the resident.
[[nodiscard]] Entity hut_resident(EntityKind kind, contracts::Vec3 feet,
                                  LevelRandom& random, const contracts::VersionBundle& bundle,
                                  bool black_cats = true, std::int64_t day_time = 0);

} // namespace circuit::gameplay
