// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

// The floor also selects the marker for a falling walking cow.
inline constexpr std::int32_t legacy_walking_min_y = -64;

[[nodiscard]] constexpr std::int32_t walking_floor(contracts::DimensionId level) noexcept {
    return level == contracts::DimensionId::overworld ? legacy_walking_min_y : 0;
}

// Offspring may mature, follow food and breed in their own dimension.
// This grants no new command, habitat or spawner origin.
[[nodiscard]] constexpr bool breeding_host(EntityKind kind, animal::BreedOrigin origin,
                                            contracts::DimensionId level) noexcept {
    if (level == contracts::DimensionId::overworld) return true;
    return contracts::valid_dimension(static_cast<std::uint8_t>(level)) &&
           kind == EntityKind::chicken &&
           (origin == animal::BreedOrigin::born || origin == animal::BreedOrigin::flock_born);
}

// An animal subject to gravity can fall below the terrain without leaving the horizontal
// column. The v15 rule and origin are verified at admission.
// Keep the regular restore safety bound and the old stationary interval.
[[nodiscard]] inline bool valid_animal_height(const Entity& e, contracts::WorldShape shape) noexcept {
    if (shape.contains_position_y(e.position.y)) return true;
    return e.position.y < shape.min_y && e.position.y >= shape.min_y - 131072.0 &&
           e.has_breeding_activity() &&
           (e.animal().activity.origin == animal::BreedOrigin::born || e.animal().activity.walking()) &&
           !e.animal().no_gravity && !e.on_ground;
}

} // namespace circuit::gameplay
