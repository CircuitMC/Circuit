// SPDX-License-Identifier: AGPL-3.0-only
#include "arrow_target.hpp"
#include "internal.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace circuit::gameplay::detail {

double arrow_margin(const RuleContext& ctx, const Entity& arrow) noexcept {
    // The later release gives a newly shot arrow two turns without
    // expansion. Rebound positions expose the contact plane directly.
    if (ctx.bundle().protocol == 769) return 0.3f;
    const auto tick = std::clamp(arrow.tick_count, 2u, 8u);
    return static_cast<float>(tick - 2) * 0.05f;
}

std::optional<double> arrow_intersection(const Entity& arrow, physics::Aabb target, double margin) noexcept {
    return segment_entry(arrow.position, arrow.velocity, target, margin);
}

std::optional<double> segment_entry(Vec3 origin, Vec3 delta, physics::Aabb target, double margin) noexcept {
    // Only entering faces count. An arrow already inside has no such
    // crossing on this segment. Allow edge roundoff on the other axes.
    constexpr double tolerance = 1e-7;
    const auto [x, y, z] = origin;
    const auto [dx, dy, dz] = delta;
    const std::array p{x, y, z}, v{dx, dy, dz};
    const std::array lo{target.min_x - margin, target.min_y - margin, target.min_z - margin};
    const std::array hi{target.max_x + margin, target.max_y + margin, target.max_z + margin};
    double nearest = 1;
    for (int axis = 0; axis < 3; ++axis) {
        if (std::abs(v[axis]) <= tolerance) continue;
        const auto face = v[axis] > 0 ? lo[axis] : hi[axis];
        const auto t = (face - p[axis]) / v[axis];
        if (!(t > 0 && t < nearest)) continue;
        const auto within = [&](int side) {
            const auto q = p[side] + t * v[side];
            return q > lo[side] - tolerance && q < hi[side] + tolerance;
        };
        if (within((axis + 1) % 3) && within((axis + 2) % 3)) nearest = t;
    }
    if (nearest == 1) return std::nullopt;
    return nearest;
}

int roll_arrow_damage(Entity& arrow) {
    // Minecraft Wiki, Arrow / Damage. A critical draw uses only the
    // projectile's persisted stream. Non-critical hits consume no draws.
    const auto& shot = *arrow.arrow().shot;
    const auto [x, y, z] = arrow.velocity;
    const auto speed = static_cast<float>(std::sqrt(x * x + y * y + z * z));
    const float scale = shot.power ? 2.5f + shot.power * 0.5f : 2.0f;
    // Skeletons roll a base and summons can specify it. Keep float
    // multiplication for historic player and dispenser records.
    const auto base = shot.mob || (shot.ownerless && arrow.arrow_damage() != 2.)
                        ? static_cast<int>(std::ceil(speed * (arrow.arrow_damage() + (scale - 2.f))))
                        : static_cast<int>(std::ceil(speed * scale));
    if (!shot.critical) return base;
    auto rng = own_random(arrow);
    const auto bonus = rng.next_int(base / 2 + 2);
    keep_random(arrow, rng);
    return base + bonus;
}

} // namespace circuit::gameplay::detail
