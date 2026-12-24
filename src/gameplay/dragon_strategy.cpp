// SPDX-License-Identifier: AGPL-3.0-only
#include "dragon_strategy.hpp"
#include "dragon_hit.hpp"
#include "dragon_motion.hpp"
#include "dragon_parts.hpp"
#include "block_ray.hpp"
#include "end_fountain.hpp"
#include "fireball.hpp"
#include "internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/light.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {
using contracts::TraceKind;
namespace {
using Phase = DragonPhase;
constexpr double rad = std::numbers::pi / 180.;

double squared(Vec3 a, Vec3 b) {
    const double x = a.x-b.x, y = a.y-b.y, z = a.z-b.z;
    return x*x + y*y + z*z;
}

std::optional<Presence> victim(RuleContext& ctx, Vec3 center, double range, double vertical,
                               contracts::PlayerKey preferred = {}) {
    std::optional<Presence> target;
    double nearest = range * range;
    for (const auto& p : ctx.presences()) {
        if (p.spectator || std::abs(p.position.y-center.y) > vertical) continue;
        const auto distance = squared(center, p.position);
        if (distance > range*range || (distance >= nearest && p.player != preferred)) continue;
        const auto* owner = ctx.peek_player(p.player);
        if (!owner || !owner->avatar || !survival_like(owner->avatar->game_mode) ||
            owner->avatar->living.dead || owner->avatar->awaiting_credits) continue;
        if (p.player == preferred) return p;
        nearest = distance;
        target = p;
    }
    return target;
}

void steer(DragonState& d, Vec3 to) {
    d.waypoint = to;
    d.has_waypoint = true;
}

Vec3 pedestal(RuleContext& ctx) {
    const auto* state = ctx.end_fight();
    const auto p = state && state->portal ? *state->portal : arena::fountain_site(ctx);
    return {p.x + .5, p.y + 4., p.z + .5};
}

void patrol(RuleContext& ctx, Entity& e, LevelRandom& random, bool outbound) {
    auto& d = e.dragon();
    const auto* state = ctx.end_fight();
    const bool outer = state && state->crystals;
    const int points = outer ? 12 : 8;
    const int radius = outer ? 60 : 40;
    const auto polar = std::atan2(e.position.z, e.position.x);
    if (!d.phase_ticks || !d.has_waypoint)
        d.node = static_cast<std::uint8_t>((int(std::round(points*polar / (2*std::numbers::pi))) + points) % points);
    if (random.next_int(8) == 0) {
        d.clockwise = !d.clockwise;
        d.node = (d.node + points/2) % points;
    }
    d.node = (d.node + (d.clockwise ? 1 : points-1)) % points;
    const double angle = (2 * std::numbers::pi * d.node) / points;
    const int x = int(std::floor(radius*std::cos(angle))), z = int(std::floor(radius*std::sin(angle)));
    int y = outer ? 73 : 88;
    for (int h = 255; h > y; --h) {
        const auto block = ctx.block({x,h,z});
        if (block.is_unloaded()) break;
        if (motion_blocking_no_leaves(block)) {
            y = h + (outer ? 6 : 16);
            break;
        }
    }
    steer(d, {double(x), y + (outbound ? 20. : random.next_float()*20.), double(z)});
}

void circling(RuleContext& ctx, Entity& e, LevelRandom& random) {
    auto& d = e.dragon();
    const auto distance = squared(e.position, d.waypoint);
    if (d.has_waypoint && distance >= 100 && distance <= 22500) return;
    const auto* fight = ctx.end_fight();
    if (d.has_waypoint && !fight) {
        patrol(ctx, e, random, false);
        return;
    }
    if (fight && d.has_waypoint) {
        if (random.next_int(3 + int(std::min(fight->crystals, 1000U))) == 0) {
            dragon_phase(ctx, e, Phase::approach);
            const auto p = pedestal(ctx);
            const auto closest = victim(ctx, p, 128, 128);
            const double a = closest ? std::atan2(p.z - closest->position.z, p.x - closest->position.x) : 0.;
            steer(d, {p.x + 40*std::cos(a), p.y + 35., p.z + 40*std::sin(a)});
            return;
        }
        if (const auto target = victim(ctx, e.position, 128, 128);
            target && random.next_int(4) == 0) {
            d.target = target->player;
            dragon_phase(ctx, e, Phase::strafe);
            return;
        }
    }
    patrol(ctx, e, random, false);
}

bool aligned(const Entity& actor, Vec3 p, double degrees) {
    const auto dx = p.x - actor.position.x, dz = p.z - actor.position.z;
    const auto yaw = actor.dragon().yaw * rad;
    return dx*std::sin(yaw) - dz*std::cos(yaw) >= std::hypot(dx,dz)*std::cos(degrees*rad);
}

void strafe(RuleContext& ctx, Entity& e) {
    auto& d = e.dragon();
    const auto target = victim(ctx, e.position, 150, 150, d.target);
    if (!target || d.phase_ticks >= 400) return dragon_phase(ctx, e, Phase::circle);
    d.target = target->player;
    const auto p = target->position;
    const auto distance = squared(e.position, p);
    const auto head = dragon_parts(e)[0].feet;
    const auto from = Vec3{head.x, head.y + .5, head.z};
    const auto aim = Vec3{p.x, p.y + .9, p.z};
    steer(d, {p.x, p.y + std::min(10., std::sqrt(distance)/20. + .4), p.z});
    if (distance >= 64*64 || first_block(ctx, from, aim, RayPurpose::projectile)) {
        if (d.attack_ticks) --d.attack_ticks;
        return;
    }
    ++d.attack_ticks;
    if (d.attack_ticks < 5 || !aligned(e, p, 10)) return;
    const Vec3 delta{aim.x-from.x, aim.y-from.y, aim.z-from.z};
    if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(from)))) return;
    const auto id = e.id;
    const bool silent = d.silent;
    const auto cell = contracts::block_of(e.position);
    if (launch_dragon_fireball(ctx, e, from, delta)) {
        if (!silent) ctx.record(TraceKind::level_event, cell, 1017);
        if (auto* actor = ctx.entity(id)) dragon_phase(ctx, *actor, Phase::circle);
    }
}

void sitting(RuleContext& ctx, Entity& e) {
    auto& d = e.dragon();
    e.velocity = {};
    if (d.phase == Phase::scan) {
        if (const auto close = victim(ctx, e.position, 20, 10)) {
            if (d.phase_ticks > 25) dragon_phase(ctx, e, Phase::roar);
            else if (!aligned(e, close->position, 10.)) turn_dragon(e, close->position);
        } else if (d.phase_ticks >= 100) {
            const auto target = victim(ctx, e.position, 150, 150);
            dragon_phase(ctx, e, Phase::takeoff);
            if (target && ctx.difficulty()) {
                dragon_phase(ctx, e, Phase::charge);
                d.target = target->player;
                steer(d, target->position);
            }
        }
        return;
    }
    if (d.phase == Phase::roar) {
        if (d.phase_ticks >= 40) {
            dragon_phase(ctx, e, Phase::breath);
            if (d.breath_count < 4) ++d.breath_count;
        }
        return;
    }
    if (d.phase_ticks >= 200) {
        dragon_phase(ctx, e, d.breath_count >= 4 ? Phase::takeoff : Phase::scan);
        return;
    }
    if (d.phase_ticks == 10) {
        const auto head = dragon_parts(e)[0].feet;
        const auto angle = d.yaw * rad;
        Vec3 center{head.x + 2.5*std::sin(angle), head.y + .5, head.z - 2.5*std::cos(angle)};
        auto block = contracts::block_of(center);
        if (!ctx.chunk_generation(contracts::chunk_of(block))) return;
        while (block.y >= ctx.world().min_y && ctx.block(block).is_air()) --block.y;
        if (block.y >= ctx.world().min_y) center.y = block.y + 1.;
        (void)launch_dragon_breath(ctx, e, center);
    }
}
} // namespace

void retire_breath(RuleContext& ctx, const Entity& dragon) {
    const auto p = contracts::block_of(dragon.position);
    const auto owner = dragon.uuid;
    for (auto id : ctx.entities_in_cells({p.x-32, ctx.world().min_y, p.z-32}, {p.x+32, p.y+16, p.z+32})) {
        const auto* e = ctx.peek_entity(id);
        if (!e || e->kind != EntityKind::area_effect_cloud || e->area_cloud().dragon_mode != DragonCloud::perched ||
            e->area_cloud().dragon_owner != owner) continue;
        ctx.record(TraceKind::entity_removed, contracts::block_of(e->position), id.value,
                   static_cast<std::uint64_t>(RemovalReason::despawned));
        ctx.remove_entity(id);
    }
}

void dragon_strategy(RuleContext& ctx, Entity& e) {
    auto& d = e.dragon();
    if (d.phase_ticks < UINT16_MAX) ++d.phase_ticks;
    switch (d.phase) {
    case Phase::hover:
        if (!d.has_waypoint) steer(d, e.position);
        break;
    case Phase::circle: {
        auto random = own_random(e);
        circling(ctx, e, random);
        keep_random(e, random);
        break;
    }
    case Phase::strafe: strafe(ctx, e); break;
    case Phase::approach:
        if (!d.has_waypoint || squared(e.position, d.waypoint) < 100 || d.phase_ticks > 300) {
            dragon_phase(ctx, e, Phase::land);
            steer(d, pedestal(ctx));
        }
        break;
    case Phase::land: {
        const auto p = pedestal(ctx);
        steer(d, p);
        if (squared(e.position, p) < 1.) {
            d.breath_count = 0;
            e.velocity = {};
            dragon_phase(ctx, e, Phase::scan);
        }
        break;
    }
    case Phase::takeoff:
        if (!d.has_waypoint) {
            auto random = own_random(e);
            patrol(ctx, e, random, true);
            keep_random(e, random);
        } else if (squared(e.position, pedestal(ctx)) > 100) dragon_phase(ctx, e, Phase::circle);
        break;
    case Phase::breath: case Phase::scan: case Phase::roar:
        sitting(ctx, e);
        break;
    case Phase::charge: {
        const auto distance = squared(e.position, d.waypoint);
        if (!d.has_waypoint || d.attack_ticks >= 10) dragon_phase(ctx, e, Phase::circle);
        else if (d.attack_ticks || distance < 100 || distance > 22500) ++d.attack_ticks;
        break;
    }
    case Phase::dying: {
        const auto center = pedestal(ctx);
        const auto distance = squared(e.position, center);
        if (distance < 100 || distance > 22500) {
            d.health = 0;
            e.velocity = {};
            ctx.record(TraceKind::dragon_death, contracts::block_of(e.position), e.id.value, 0, d.silent);
        } else {
            d.health = 1;
            steer(d, center);
        }
        break;
    }
    }
}

} // namespace circuit::gameplay::detail
