// SPDX-License-Identifier: AGPL-3.0-only
#include "block_ray.hpp"
#include "piston_motion.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/shifted_shapes.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {
using contracts::Vec3;

// Where the segment from `from` to `to` first meets a block's collision
// box, visiting the cells it passes through in order.
template<class Read, class Boxes>
static std::optional<BlockIntersection> first_block_along(Vec3 from, Vec3 to, RayPurpose purpose,
                                                         const Read& read, const Boxes& boxes_of, bool flying = false) {
    const std::array<double, 3> start{from.x, from.y, from.z}, delta{to.x - from.x, to.y - from.y, to.z - from.z};
    std::array<std::int32_t, 3> cell{static_cast<std::int32_t>(std::floor(from.x)), static_cast<std::int32_t>(std::floor(from.y)),
                                     static_cast<std::int32_t>(std::floor(from.z))};
    const std::array<std::int32_t, 3> last{static_cast<std::int32_t>(std::floor(to.x)), static_cast<std::int32_t>(std::floor(to.y)),
                                           static_cast<std::int32_t>(std::floor(to.z))};
    std::array<int, 3> step{};
    std::array<double, 3> t_max{}, t_delta{};
    for (int i = 0; i < 3; ++i) {
        step[i] = delta[i] > 0.0 ? 1 : delta[i] < 0.0 ? -1 : 0;
        if (step[i] == 0) {
            t_max[i] = t_delta[i] = 2.0;
            continue;
        }
        const double boundary = step[i] > 0 ? std::floor(start[i]) + 1.0 : std::floor(start[i]);
        t_max[i] = (boundary - start[i]) / delta[i];
        t_delta[i] = static_cast<double>(step[i]) / delta[i];
    }
    // What does not move meets no block, not even one it is inside (push_head_b).
    const bool still = flying && delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2] < 1.0e-7;
    double entered_cell = 0;
    for (int guard = 0; guard < 4096; ++guard) {
        const BlockPos p{cell[0], cell[1], cell[2]};
        const auto at = [&](double t, int axis) {
            return BlockIntersection{{from.x + t * delta[0], from.y + t * delta[1], from.z + t * delta[2]}, p, axis, t};
        };
        if (purpose != RayPurpose::projectile && !contracts::within_border(p)) return at(entered_cell, 0);
        const auto s = read(p);
        if (purpose != RayPurpose::projectile && s.is_unloaded()) return at(entered_cell, 0);
        if (!s.is_air() && !still) {
            std::optional<double> best;
            int axis = 0;
            const auto boxes = s.is_unloaded() ? std::span<const registry::Box>{} : boxes_of(p, s);
            for (const auto& b : boxes) {
                const std::array<double, 3> low{p.x + b.min_x, p.y + b.min_y, p.z + b.min_z};
                const std::array<double, 3> high{p.x + b.max_x, p.y + b.max_y, p.z + b.max_z};
                double t0 = 0.0, t1 = 1.0;
                int entered = -1;
                bool inside = true, missed = false;
                for (int i = 0; i < 3 && !missed; ++i) {
                    if (delta[i] == 0.0) {
                        if (start[i] < low[i] || start[i] > high[i]) missed = true;
                        inside = inside && start[i] > low[i] && start[i] < high[i];
                        continue;
                    }
                    double ta = (low[i] - start[i]) / delta[i], tb = (high[i] - start[i]) / delta[i];
                    if (ta > tb) std::swap(ta, tb);
                    inside = inside && ta < 0.0;
                    if (ta > t0) t0 = ta, entered = i;
                    t1 = std::min(t1, tb);
                    if (t0 > t1) missed = true;
                }
                if (missed) continue;
                // A segment that starts inside a box hits it at once. What flies does
                // so where a thousandth of its way is inside already, so also from the
                // face itself (lift_kinds_b, push_slime_b: arrows set down on a block).
                if (flying) inside = t0 < 0.001 && t1 > 0.001;
                if (inside) entered = -1;
                const double t = inside ? 0.001 : t0;
                if (!best || t < *best) {
                    best = t;
                    // Inside: the face its main motion leads to.
                    axis = entered >= 0 ? entered
                         : std::abs(delta[0]) >= std::abs(delta[1]) && std::abs(delta[0]) >= std::abs(delta[2]) ? 0
                         : std::abs(delta[1]) >= std::abs(delta[2])                                         ? 1
                                                                                                           : 2;
                }
            }
            if (best) return at(*best, axis);
        }
        if (cell == last) return std::nullopt;
        const int axis = t_max[0] <= t_max[1] ? (t_max[0] <= t_max[2] ? 0 : 2) : (t_max[1] <= t_max[2] ? 1 : 2);
        if (t_max[axis] > 1.0) return std::nullopt;
        entered_cell = t_max[axis];
        cell[axis] += step[axis];
        t_max[axis] += t_delta[axis];
    }
    return std::nullopt;
}

std::optional<BlockIntersection> first_block(RuleContext& ctx, Vec3 from, Vec3 to, RayPurpose purpose) {
    std::vector<registry::Box> room;
    return first_block_along(from, to, purpose, [&](BlockPos p) {
        return ctx.world().contains_y(p.y) ? ctx.block(p) : blocks::air();
    }, [&](BlockPos p, BlockState s) {
        // Only for flying bodies is it observed that moving blocks stop them.
        return purpose == RayPurpose::outline    ? physics::outline_boxes(s, p, ctx.bundle(), room)
             : purpose == RayPurpose::projectile ? boxes_struck(ctx, p, s, room)
                                                 : physics::collision_boxes(s, p, ctx.bundle());
    }, purpose == RayPurpose::projectile && ctx.bundle().rules->id == contracts::portal_rules);
}

std::optional<BlockIntersection> flight_stop(RuleContext& ctx, Vec3 from, Vec3 to) {
    auto hit = first_block(ctx, from, to, RayPurpose::projectile);
    const auto edges = ctx.border();
    const auto end = hit ? hit->at : to;
    if (!edges.contains(from.x, from.z) || edges.contains(end.x, end.z)) return hit;
    // Observed on both official servers: only the coordinate beyond the edge
    // is held back, the others make their whole move.
    const auto at = edges.clamp(end);
    const auto share = [](double a, double b, double held) { return b == a ? 1. : (held - a) / (b - a); };
    const double x = at.x == end.x ? 1. : share(from.x, to.x, at.x), z = at.z == end.z ? 1. : share(from.z, to.z, at.z);
    return BlockIntersection{at, contracts::block_of(at), x <= z ? 0 : 2, std::clamp(std::min(x, z), 0., 1.), true};
}

bool clear_view(Vec3 from, Vec3 to, const contracts::VersionBundle& bundle, const std::function<BlockState(BlockPos)>& read) {
    return !first_block_along(from, to, RayPurpose::item, read, [&](BlockPos at, BlockState s) {
        return physics::collision_boxes(s, at, bundle);
    });
}

std::optional<contracts::BlockHit> brush_hit(Vec3 eye, float yaw, float pitch, double reach,
                                             const contracts::VersionBundle& bundle, const std::function<BlockState(BlockPos)>& read) {
    if (!std::isfinite(yaw) || !std::isfinite(pitch) || !contracts::within_border(eye) ||
        !(reach > 0 && reach <= 64) || !std::isfinite(eye.y) || std::abs(eye.y) > 30000000) return {};
    constexpr auto degrees = std::numbers::pi / 180.;
    const double y = yaw * degrees, p = pitch * degrees, horizontal = reach * std::cos(p);
    const Vec3 end{eye.x - std::sin(y) * horizontal, eye.y - reach * std::sin(p), eye.z + std::cos(y) * horizontal};
    std::vector<registry::Box> room;
    const auto hit = first_block_along(eye, end, RayPurpose::outline, read, [&](BlockPos at, BlockState s) {
        return physics::outline_boxes(s, at, bundle, room);
    });
    if (!hit || !contracts::within_border(hit->block) || read(hit->block).is_unloaded()) return {};
    using enum contracts::Direction;
    const auto face = hit->axis == 0 ? (end.x > eye.x ? west : east) :
                      hit->axis == 1 ? (end.y > eye.y ? down : up) :
                                       (end.z > eye.z ? north : south);
    const auto local = [](double f) { return static_cast<float>(std::clamp(f, 0., 1.)); };
    return contracts::BlockHit{hit->block, face, local(hit->at.x - hit->block.x),
                                local(hit->at.y - hit->block.y), local(hit->at.z - hit->block.z)};
}

} // namespace circuit::gameplay::detail
