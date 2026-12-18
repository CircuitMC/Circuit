// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

// A newborn can fall below the terrain without leaving the horizontal
// column. The v15 rule and primary dimension are verified at admission.
// Keep the regular restore safety bound and the old stationary interval.
[[nodiscard]] inline bool valid_animal_height(const Entity& e, contracts::WorldShape shape) noexcept {
    if (shape.contains_position_y(e.position.y)) return true;
    return e.position.y < shape.min_y && e.position.y >= shape.min_y - 131072.0 &&
           e.has_breeding_activity() && e.animal().activity.origin == animal::BreedOrigin::born &&
           !e.animal().no_gravity && !e.on_ground;
}

} // namespace circuit::gameplay
