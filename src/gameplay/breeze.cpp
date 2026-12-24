// SPDX-License-Identifier: AGPL-3.0-only
#include "breeze.hpp"
#include "block_ray.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "wind_charge.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace circuit::gameplay::detail::breeze {
namespace {
using contracts::Vec3;
using contracts::BlockPos;

void cue(RuleContext& ctx, const Entity& e, TraceKind kind) {
    if (!e.mob().silent) projectile_sound(ctx, kind, e.id, e.position, 1.f);
}

bool clear(RuleContext& ctx, BlockPos at) {
    if (!contracts::within_border(at) || !ctx.world().contains_y(at.y)) return false;
    const auto state = ctx.block(at);
    return !state.is_unloaded() && !has_collision(state);
}

// Sample the intended flight before entering the windup. Missing
// columns are never safe places to land or to pass through.
std::optional<Vec3> path(RuleContext& ctx, Vec3 start, BlockPos landing) {
    const auto dx = landing.x + .5 - start.x, dz = landing.z + .5 - start.z;
    const auto d = std::hypot(dx, dz);
    if (d < 1. || d > 32.) return {};
    const auto range = d - .5;
    for (const auto degrees : {40., 55., 60., 75.}) {
        const auto angle = degrees * std::numbers::pi / 180.;
        const auto c = std::cos(angle);
        const auto divisor = range * std::sin(2. * angle) - 2. * (landing.y - start.y) * c * c;
        if (!(divisor > 0)) continue;
        const auto speed = .95 * std::sqrt(.08 * range * range / divisor);
        if (speed > 1.5) continue;
        const auto horizontal = speed * c;
        const Vec3 launch{dx / d * horizontal, speed * std::sin(angle), dz / d * horizontal};
        bool open = true;
        const auto steps = static_cast<int>(std::ceil(range / horizontal * 2.));
        for (int i = 1; i < steps; ++i) {
            const auto t = .5 * i;
            const Vec3 sample{start.x + launch.x * t, start.y + (launch.y - .04 * (t - 1.)) * t,
                              start.z + launch.z * t};
            if (sample.y < landing.y && t > .25 * steps) break;
            const auto at = contracts::block_of(sample);
            if (!clear(ctx, at) || !clear(ctx, contracts::block_of({sample.x, sample.y + 1.77f, sample.z}))) {
                open = false;
                break;
            }
        }
        if (open) return launch;
    }
    return {};
}

std::optional<BlockPos> select_landing(RuleContext& ctx, Vec3 start, Vec3 prey, LevelRandom& random) {
    for (int attempt = 0; attempt < 6; ++attempt) {
        const double angle = random.next_double() * 2. * std::numbers::pi;
        const auto distance = 4. + random.next_double() * 4.;
        const auto p = contracts::block_of({prey.x + std::cos(angle) * distance, prey.y,
                                            prey.z + std::sin(angle) * distance});
        for (int dy = 4; dy >= -6; --dy) {
            const BlockPos at{p.x, p.y + dy, p.z};
            if (!clear(ctx, at) || !clear(ctx, at.relative(Direction::up))) continue;
            const auto under = at.relative(Direction::down);
            if (!ctx.world().contains_y(under.y)) continue;
            const auto floor = ctx.block(under);
            if (floor.is_unloaded() || !has_collision(floor)) continue;
            if (path(ctx, start, at)) return at;
            break;
        }
    }
    return {};
}

void launch(RuleContext& ctx, Entity& e, Vec3 target, bool player) {
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1))
        throw std::overflow_error("cannot reserve a breeze projectile identity");
    const Vec3 muzzle{e.position.x, e.position.y + 1.1850000023841858, e.position.z};
    auto random = own_random(e);
    const double fraction = std::array{.3, .5, .8}[static_cast<std::size_t>(random.next_int(3))];
    const double dx = target.x - muzzle.x, dz = target.z - muzzle.z;
    const double dy = target.y + (player ? 1.8f : 2.7f) * fraction - muzzle.y;
    const auto distance = std::hypot(dx, dy, dz);
    if (!(distance > 1.e-4) || first_block(ctx, muzzle, {target.x, muzzle.y + dy, target.z}, RayPurpose::item)) return;
    LevelRandom flight(random.next_long());
    const auto component = [&](double a) {
        const auto first = flight.next_double();
        return (a / distance + (first - flight.next_double()) * .0172275 * (5. - ctx.difficulty())) * .7;
    };
    auto charge = create_wind_charge(EntityKind::breeze_wind_charge, muzzle,
        {component(dx), component(dy), component(dz)}, e.uuid, ctx.bundle());
    charge.last_tick = ctx.now();
    keep_random(charge, flight);
    keep_random(e, random);
    const auto id = e.id;
    const auto at = e.position;
    const auto silent = e.mob().silent;
    const auto shot = ctx.spawn_entity(charge);
    record_spawn(ctx, shot, charge);
    if (!silent) projectile_sound(ctx, TraceKind::breeze_shoot, id, at, 1.f);
}
} // namespace

void turn(RuleContext& ctx, Entity& e, std::optional<Vec3> prey) {
    auto& m = e.mob();
    auto& state = m.edit_breeze();
    const bool player = m.activity.target != contracts::PlayerKey{};
    if (player) {
        if (const auto seen = ctx.presence_of(m.activity.target)) prey = seen->position;
    }
    // Expiring memories spend their last visible turn at TTL zero.
    if (state.jump_cooldown) --state.jump_cooldown;
    if (state.shoot_cooldown) --state.shoot_cooldown;
    if (state.shoot) --state.shoot;
    if (state.recovering) {
        if (!--state.recovering) {
            state.shoot = 0;
            state.shoot_cooldown = 11;
        }
        return;
    }
    if (state.charging) {
        if (!--state.charging) {
            state.recovering = 5;
            if (prey && !m.activity.unseen) launch(ctx, e, *prey, player);
        }
        return;
    }
    if (state.landing) {
        if (state.jump_cooldown) {
            state.landing.reset();
            return;
        }
        if (state.inhaling) {
            if (--state.inhaling) return;
            if (const auto v = path(ctx, e.position, *state.landing)) {
                e.velocity = *v;
                e.on_ground = false;
                m.yaw = arrow_angle(v->x, v->z) - 90.f;
                cue(ctx, e, TraceKind::breeze_jump);
            } else {
                state.landing.reset();
                state.jump_cooldown = 11;
                state.shoot = 61;
            }
            return;
        }
        if (e.on_ground || water_at(ctx, entity_box(e)).inside) {
            state.jump_cooldown = 11;
            state.shoot = 101;
            cue(ctx, e, TraceKind::breeze_land);
        }
        return;
    }
    if (state.sliding) {
        if (!--state.sliding) {
            state.shoot = 61;
            return;
        }
        if (e.on_ground) {
            const auto bearing = m.yaw * (std::numbers::pi / 180.);
            e.velocity.x -= std::sin(bearing) * .14;
            e.velocity.z += std::cos(bearing) * .14;
        }
        return;
    }
    if (!prey || m.activity.unseen) return;
    const auto dx = prey->x - e.position.x, dz = prey->z - e.position.z;
    const auto distance = std::hypot(dx, dz);
    if (state.shoot && !state.shoot_cooldown) {
        if (distance < 16.) {
            m.yaw = m.head_yaw;
            state.charging = 16;
            cue(ctx, e, TraceKind::breeze_charge);
            return;
        }
        state.shoot = 0;
    }
    if (!e.on_ground || state.jump_cooldown) return;
    auto random = own_random(e);
    if (distance >= 4. && distance <= 24.) {
        state.landing = select_landing(ctx, e.position, *prey, random);
        if (state.landing) {
            state.inhaling = 11;
            m.yaw = m.head_yaw;
            keep_random(e, random);
            cue(ctx, e, TraceKind::breeze_inhale);
            return;
        }
    }
    // If it is crowded or cannot jump under the ceiling, move
    // laterally before the next shot. Ordinary terrain clips the slide.
    const float outward = distance < 4. ? 180.f : 0.f;
    m.yaw = std::remainder(m.head_yaw + outward + (random.next_float() - .5f) * 140.f, 360.f);
    state.sliding = static_cast<std::uint8_t>(18 + random.next_int(18));
    keep_random(e, random);
    cue(ctx, e, TraceKind::breeze_slide);
}

} // namespace circuit::gameplay::detail::breeze
