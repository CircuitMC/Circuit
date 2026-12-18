// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ground_path.hpp"
#include <circuit/gameplay/physics.hpp>
#include <span>
#include <vector>

namespace circuit::gameplay::animal {

// Candidate order and group membership come from the caller. This check
// neither picks a species nor reserves identities or consumes random draws.
struct SpawnSite {
    contracts::AnimalSpecies species;
    std::int32_t age;
    contracts::Vec3 feet;
};
enum class SiteStatus { clear, unsupported, blocked, occupied, unavailable, invalid };

// Full cubes with integral standing height only. Every accepted body also
// blocks later sites in the same group. Unavailable sites reserve nothing.
[[nodiscard]] std::vector<SiteStatus> check_ground_group(const GroundView&, std::span<const SpawnSite>,
                                                        std::span<const physics::Aabb> occupied = {});

} // namespace circuit::gameplay::animal
