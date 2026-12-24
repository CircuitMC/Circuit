// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/sky.hpp>
#include <circuit/contracts/ids.hpp>
#include <cmath>
#include <numbers>

namespace circuit::gameplay {

// Deflection uses the view direction directly. Negate yaw before
// looking up cosine: truncation near a table boundary is asymmetric.
[[nodiscard]] inline contracts::Vec3 fireball_direction(float yaw, float pitch) noexcept {
    if (std::abs(yaw) > 1.e12f) yaw = std::fmod(yaw, 360.f);
    constexpr auto radians = std::numbers::pi_v<float> / 180.f;
    const auto turn = -yaw * radians;
    const auto tilt = pitch * radians;
    const double x = table_sin(turn) * table_cos(tilt);
    const double y = -table_sin(tilt);
    const double z = table_cos(turn) * table_cos(tilt);
    const double norm = std::sqrt(x * x + y * y + z * z);
    return {x / norm, y / norm, z / norm};
}

} // namespace circuit::gameplay
