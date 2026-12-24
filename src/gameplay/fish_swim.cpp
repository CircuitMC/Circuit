// SPDX-License-Identifier: AGPL-3.0-only
#include "fish_swim.hpp"
#include "entity_bearing.hpp"
#include <circuit/gameplay/animal_motion.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {

void steer_swimmer(Entity& e, Vec3& velocity, int protocol, double goal_speed) noexcept {
    auto& f = e.fish();
    auto& path = f.activity;
    const auto dx = path.waypoint.x + .5 - e.position.x;
    const auto dy = path.waypoint.y - e.position.y;
    const auto dz = path.waypoint.z + .5 - e.position.z;
    const auto length = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (length < 1.e-6) return;

    // The water trials distinguish rounding the goal speed once from
    // rounding the .7 base before applying the avoidance multiplier.
    double base = .7;
    if (!e.animal_effects().empty()) {
        const auto effects = AnimalMotionEffects::read(e.animal_effects());
        if (const auto m = effects.speed_modifier()) base *= 1. + m->amount;
        if (const auto m = effects.slowness_modifier()) base *= 1. + m->amount;
    }
    const float target = static_cast<float>(std::clamp(base * goal_speed, 0., 64.));
    path.speed += .125f * (target - path.speed);
    velocity.y += .1 * path.speed * (dy / length);

    if (dx || dz) {
        constexpr auto degrees = 180. / std::numbers::pi;
        f.yaw = static_cast<float>(entity_bearing(dx, dz) * degrees) - 90.f;
        if (f.yaw < 0.f) f.yaw += 360.f;
        f.head_yaw = f.yaw;
    }
    f.pitch = 0;
    const auto angle = f.yaw * (std::numbers::pi_v<float> / 180.f);
    // Axis-aligned starts measure .0010804500263828774 on 769 and
    // .0011024999968148764 on 772 after water drag at the nearer speed.
    const auto forward = path.speed * (protocol == 769 ? .98f : 1.f);
    const double acceleration = static_cast<double>(forward) * .01f;
    velocity.x -= acceleration * table_sin(angle);
    velocity.z += acceleration * table_cos(angle);
}

} // namespace circuit::gameplay::detail
