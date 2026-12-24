// SPDX-License-Identifier: AGPL-3.0-only
#include "ground_walk.hpp"
#include "footsteps.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include "entity_bearing.hpp"
#include "ground_path.hpp"
#include "internal.hpp"
#include <circuit/gameplay/animal_motion.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;
animal::GroundView walking_surface(RuleContext& ctx, bool strider = false) {
    using animal::GroundCell;
    return {ctx.world(), [&ctx](contracts::ChunkPos chunk) { return ctx.chunk_generation(chunk).has_value(); },
            [&ctx, strider](BlockPos p) {
                const auto state = ctx.block(p);
                if (state.is_unloaded()) return GroundCell::unknown;
                if (state.is_air() || is_plate(state.type())) return GroundCell::open;
                if (strider && is_lava_source(state)) return GroundCell::solid;
                // A magma block has the right shape for a foothold but
                // inflicts damage even when the block above is air.
                if (state.is(BlockType::other)) {
                    const auto block = registry::block_of(state.registry_state());
                    if (block && registry::game_name(*block) == "magma_block")
                        return strider ? GroundCell::solid : GroundCell::barrier;
                }
                const auto boxes = physics::collision_boxes(state, ctx.bundle().schema.content_release);
                if (boxes.size() == 1) {
                    const auto& b = boxes.front();
                    if (b.min_x == 0 && b.min_y == 0 && b.min_z == 0 &&
                        b.max_x == 1 && b.max_y == 1 && b.max_z == 1) return GroundCell::solid;
                }
                return GroundCell::barrier;
            }};
}

// A body at rest on the edge of a block has its center over the drop
// beside it. Its route starts on the supported cell it overlaps most.
BlockPos foothold(const animal::GroundView& map, const Entity& e, float width, BlockPos from) {
    using animal::GroundCell;
    const auto open = [&](BlockPos p) {
        return map.world.contains_y(p.y) && contracts::within_border(p) && map.available(contracts::chunk_of(p)) &&
               map.read(p) == GroundCell::open;
    };
    if (!e.on_ground || width > 1.f || !open({from.x, from.y - 1, from.z})) return from;
    const double reach = static_cast<double>(width) * .5 - 1e-7;
    auto best = from;
    double nearest = 4.;
    for (int x = -1; x <= 1; ++x) for (int z = -1; z <= 1; ++z) {
        const BlockPos p{from.x + x, from.y, from.z + z}, below{p.x, p.y - 1, p.z};
        const double dx = p.x + .5 - e.position.x, dz = p.z + .5 - e.position.z;
        if (std::abs(dx) >= .5 + reach || std::abs(dz) >= .5 + reach || dx*dx + dz*dz >= nearest || !open(p) ||
            !map.world.contains_y(below.y) || map.read(below) != GroundCell::solid) continue;
        nearest = dx*dx + dz*dz;
        best = p;
    }
    return best;
}

AnimalMotionEffects thrust(RuleContext& ctx, const Entity& e, GroundWalker profile, float yaw, Vec3& speed) {
    const float angle = yaw * (std::numbers::pi_v<float> / 180.f);
    // At .25 speed, the two releases add .06125 and .0625. At
    // .23 speed, this same release distinction gives the observed
    // post-friction magnitudes .028305737774353114 and .028883404402804506.
    const auto effects = AnimalMotionEffects::read(e.animal_effects(), 0,
                                                    e.contact.frost_modifier ? e.frozen_ticks : 0);
    const auto attribute = effects.movement_speed(profile.speed + footsteps::speed_bonus(ctx, e));
    const float forward = std::min(1.f, ctx.bundle().protocol == 769 ? attribute * .98f : attribute);
    // After takeoff the incoming walk input is retained. The reduced
    // acceleration remains a float before multiplying in double.
    const double thrust = static_cast<double>(forward) * (e.on_ground ? attribute : .02f);
    speed.x -= thrust * table_sin(angle);
    speed.z += thrust * table_cos(angle);
    return effects;
}
} // namespace

bool can_approach(RuleContext& ctx, BlockPos start, BlockPos goal, bool child) {
    const auto near = [&](BlockPos p) {
        const auto x = p.x-goal.x, y = p.y-goal.y, z = p.z-goal.z;
        return x*x + y*y + z*z <= 2;
    };
    if (near(start)) return true;
    const animal::GroundLimits limits{{child ? .3f : .6f, child ? .975f : 1.95f}, 1, 3, 48, 512};
    const auto path = animal::ground_path(walking_surface(ctx), limits, start, goal);
    return !path.nodes.empty() && near(path.nodes.back());
}

bool steer_ground(RuleContext& ctx, Entity& e, GroundWalker profile, BlockPos goal,
                  std::uint8_t& heading, float& yaw, Vec3& speed, bool wall_pursuit) {
    auto from = contracts::block_of(e.position);
    const bool strider = e.kind == EntityKind::strider;
    // The integral route uses the air cell over the lava source.
    // Collision still uses the actual half-height support.
    if (strider) {
        if (ctx.world().contains_y(from.y) && is_lava(ctx.block(from))) ++from.y;
        if (ctx.world().contains_y(goal.y) && ctx.chunk_generation(contracts::chunk_of(goal)) &&
            is_lava(ctx.block(goal))) ++goal.y;
    }
    if (from == goal) {
        heading = 0;
        return false;
    }
    if (!e.on_ground && heading) {
        thrust(ctx, e, profile, yaw, speed);
        return true;
    }
    // Limit dry-ground routing to nearby, already loaded support.
    const auto map = walking_surface(ctx, strider);
    if (!strider) from = foothold(map, e, profile.width, from);
    const auto radius = static_cast<std::uint8_t>(std::clamp(std::ceil(profile.follow), 1., 128.));
    const animal::GroundLimits limits{{profile.width, profile.height}, 1, 3, radius, 384};
    BlockPos step{};
    if (from == goal) heading = 0;
    if (heading) {
        const auto code = heading - 1;
        const auto ahead = animal::ground_step(map, limits, from, code % 3 - 1, code / 3 - 1);
        if (ahead && ahead->y == from.y) step = *ahead;
        else heading = 0;
    }
    if (from == goal) step = goal;
    else if (!heading) {
        const auto path = animal::ground_path(map, limits, from, goal);
        if (path.nodes.size() < 2) {
            if (!wall_pursuit || path.end == animal::PathEnd::incomplete ||
                path.end == animal::PathEnd::invalid) return false;
            // A spider can press against a wall while its target is
            // above ground. This is a heading, never a teleport.
            step = goal;
        } else step = path.nodes[1];
        if (path.nodes.size() >= 2)
            heading = static_cast<std::uint8_t>((step.z - from.z + 1) * 3 + step.x - from.x + 2);
    }
    const double dx = step.x + .5 - e.position.x, dz = step.z + .5 - e.position.z;
    constexpr double degrees = 180.f / std::numbers::pi_v<float>;
    const auto desired = static_cast<float>(entity_bearing(dx, dz) * degrees) - 90.f;
    auto delta = std::fmod(desired - yaw, 360.f);
    if (delta >= 180) delta -= 360;
    if (delta < -180) delta += 360;
    yaw = std::fmod(yaw + std::clamp(delta, -90.f, 90.f), 360.f);
    if (yaw < 0) yaw += 360;
    const auto effects = thrust(ctx, e, profile, yaw, speed);
    if (e.on_ground && step.y > from.y && dx * dx + dz * dz < 1.) {
        const auto* body = ground_mob_profile(e.kind);
        if (!body || step.y - e.position.y > body->step_height) speed.y = effects.jump_velocity();
    }
    return true;
}

namespace {
// Restrict searches to surfaces with clear headroom and live terrain.
// Prefer the nearest reachable source on the first accessible ring.
std::optional<BlockPos> shore(RuleContext& ctx, BlockPos from, GroundWalker body) {
    const auto map = walking_surface(ctx, true);
    const animal::GroundLimits limits{{body.width, body.height}, 1, 3, 16, 256};
    unsigned attempts = 0;
    for (int r = 1; r <= 8; ++r) {
        std::optional<BlockPos> best;
        int distance = 256;
        for (int x = -r; x <= r; ++x) for (int z = -r; z <= r; ++z) {
            if (std::max(std::abs(x), std::abs(z)) != r || x*x + z*z >= distance) continue;
            BlockPos p{from.x + x, from.y, from.z + z};
            if (!contracts::within_border(p) || !map.available(contracts::chunk_of(p))) continue;
            for (int offset : {0, -1, 1, -2, -3}) {
                p.y = from.y + offset;
                if (!ctx.world().contains_y(p.y - 1) || !ctx.world().contains_y(p.y + 1) ||
                    !is_lava_source(ctx.block({p.x, p.y - 1, p.z})) || map.read(p) != animal::GroundCell::open ||
                    (body.height > 1.f && map.read({p.x, p.y + 1, p.z}) != animal::GroundCell::open)) continue;
                const auto cost = x*x + z*z + offset*offset;
                if (cost >= distance) continue;
                distance = cost;
                best = p;
            }
        }
        if (best) {
            const auto path = animal::ground_path(map, limits, from, *best);
            if (path.nodes.size() > 1 && path.nodes.back() == *best) return best;
            if (++attempts == 3) break;
        }
    }
    return {};
}

void set_trip(Entity& e, std::optional<GroundRoam> route) {
    if (!e.set_ground_roam(route)) throw std::logic_error("invalid ground trip");
}
} // namespace

void cancel_roam(Entity& e) {
    if (e.ground_roam()) set_trip(e, {});
}

void advance_roam(Entity& e) {
    if (auto route = e.ground_roam(); route && route->heading) {
        route->heading = 0;
        set_trip(e, route);
    }
}

void roam_ground(RuleContext& ctx, Entity& e, GroundWalker walker, float& yaw, float& head_yaw, Vec3& speed) {
    auto route = e.ground_roam();
    if (route && e.tick_count - route->started >= GroundRoam::limit) {
        cancel_roam(e);
        return;
    }
    if (!e.on_ground && (!route || !route->heading)) return;
    if (e.kind == EntityKind::strider) {
        const auto at = contracts::block_of(e.position);
        if (route && !e.mob().equipped().shivering && route->goal.y == at.y + 1 &&
            route->goal.x == at.x && route->goal.z == at.z) {
            cancel_roam(e);
            return;
        }
        if (!route && e.mob().equipped().shivering &&
            (e.tick_count + static_cast<std::uint32_t>(e.id.value)) % 40 == 20) {
            if (auto target = shore(ctx, at, walker)) route = GroundRoam{*target, e.tick_count};
        }
    }
    if (!route) {
        // Spread idle queries across actor ids. Sampling uses only this
        // actor's stream and never wakes a dormant column.
        if ((e.tick_count + static_cast<std::uint32_t>(e.id.value)) % 10) return;
        auto random = own_random(e);
        if (random.next_int(12)) {
            keep_random(e, random);
            return;
        }
        const auto from = contracts::block_of(e.position);
        auto goal = from;
        goal.x += static_cast<int>(random.next_int(21)) - 10;
        goal.z += static_cast<int>(random.next_int(21)) - 10;
        keep_random(e, random);
        if (goal == from || !contracts::within_border(goal) || !ctx.chunk_generation(contracts::chunk_of(goal))) return;
        route = GroundRoam{goal, e.tick_count};
    }
    if (!ctx.chunk_generation(contracts::chunk_of(route->goal)) ||
        !steer_ground(ctx, e, walker, route->goal, route->heading, yaw, speed)) {
        cancel_roam(e);
        return;
    }
    head_yaw = yaw;
    if (route != e.ground_roam()) set_trip(e, route);
}

} // namespace circuit::gameplay::detail
