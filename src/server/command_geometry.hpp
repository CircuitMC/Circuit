// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/sky.hpp>
#include <circuit/gameplay/stance.hpp>
#include "../gameplay/entity_bearing.hpp"
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>
#include <string_view>
#include <utility>

namespace circuit::server::geometry {
using contracts::Vec3;

// Only local positions need the command context with exact coordinates
// and orientation. Ordinary placements keep their original entry path.
[[nodiscard]] inline bool local_placement(std::span<const std::string_view> args) {
    if (args.empty() || (args[0] != "setblock" && args[0] != "fill")) return false;
    return (args.size() > 1 && args[1].starts_with('^')) ||
           (args[0] == "fill" && args.size() > 4 && args[4].starts_with('^'));
}

[[nodiscard]] inline Vec3 local_point(Vec3 origin, Vec3 offset, float yaw, float pitch) {
    // Express left, up and forward in the command source's local basis.
    constexpr float radians = std::numbers::pi_v<float> / 180;
    const float heading = (yaw + 90) * radians;
    const auto direction = [heading](float elevation) {
        const float horizontal = gameplay::table_cos(elevation);
        return Vec3{gameplay::table_cos(heading) * horizontal, gameplay::table_sin(elevation),
                    gameplay::table_sin(heading) * horizontal};
    };
    const auto forward = direction(-pitch * radians);
    const auto up = direction((90 - pitch) * radians);
    const Vec3 left{up.y * forward.z - up.z * forward.y, up.z * forward.x - up.x * forward.z,
                    up.x * forward.y - up.y * forward.x};
    const auto axis = [&](double Vec3::*member) {
        return origin.*member + (forward.*member * offset.z + up.*member * offset.y + left.*member * offset.x);
    };
    return {axis(&Vec3::x), axis(&Vec3::y), axis(&Vec3::z)};
}

[[nodiscard]] inline std::pair<float, float> facing_angles(Vec3 from, Vec3 to) {
    constexpr auto degrees = 180.0 / std::numbers::pi;
    const double dx = to.x - from.x, dz = to.z - from.z;
    float yaw = static_cast<float>(std::atan2(dz, dx) * degrees) - 90;
    if (yaw < -180) yaw += 360;
    return {yaw, static_cast<float>(-std::atan2(to.y - from.y, std::hypot(dx, dz)) * degrees)};
}

// Other entities than players: recorded headings of the official servers
// carry the rounding of their fast arc tangent (tests/fixtures/commands/move-*).
[[nodiscard]] inline std::pair<float, float> body_facing(Vec3 from, Vec3 to) {
    using gameplay::detail::arrow_angle;
    const double dx = to.x - from.x, dz = to.z - from.z;
    float yaw = arrow_angle(dx, dz) - 90.f;
    if (yaw < -180) yaw += 360;
    return {yaw, 0.f - arrow_angle(std::sqrt(dx * dx + dz * dz), to.y - from.y)};
}

[[nodiscard]] inline float eye_height(gameplay::player::Stance pose, bool sneaking = false) {
    return gameplay::player::tall(pose == 3 ? 0.4f : pose == 5 || sneaking ? 1.27f : 1.62f, pose);
}
} // namespace circuit::server::geometry
