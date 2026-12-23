// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay::animal {

// An active restriction scales the attempted step and removes stored
// momentum. Collision and this turn's gravity then operate separately.
[[nodiscard]] inline Vec3 creature_displacement(CreatureDrag drag, Vec3& velocity) noexcept {
    if (drag == CreatureDrag::none) return velocity;
    const auto speed = velocity;
    velocity = {};
    switch (drag) {
    case CreatureDrag::sweet_berry_bush: return {speed.x * .8f, speed.y * .75f, speed.z * .8f};
    case CreatureDrag::powder_snow: return {speed.x * .9f, speed.y * 1.5f, speed.z * .9f};
    case CreatureDrag::cobweb: return {speed.x * .25f, speed.y * .05f, speed.z * .25f};
    case CreatureDrag::none: break;
    }
    return {};
}

} // namespace circuit::gameplay::animal
