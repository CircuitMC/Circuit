// SPDX-License-Identifier: AGPL-3.0-only
#include "airborne.hpp"
#include "entity_bearing.hpp"
#include "fireball.hpp"
#include "internal.hpp"
#include "monster_habitat.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/fireball_direction.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;

struct Aim {
    Vec3 feet;
    double middle, eyes;
    bool player;
};

std::optional<Aim> target(RuleContext& ctx, const Entity& e, std::optional<Vec3> prey) {
    // The shared defense search returns a visible iron golem for a
    // retaliating blaze. It handles that target's melee range itself.
    if (prey) return Aim{*prey, 1.35f, 2.295f, false};
    const auto key = e.mob().activity.target;
    if (key == contracts::PlayerKey{}) return {};
    const auto seen = ctx.presence_of(key);
    if (!seen) return {};
    const auto pose = ctx.player_pose(key);
    return Aim{seen->position, .5 * player::body({}, pose).max_y,
               player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose), true};
}

double square_distance(Vec3 a, Vec3 b) {
    const auto x = b.x - a.x, y = b.y - a.y, z = b.z - a.z;
    return x * x + y * y + z * z;
}

void fire_large(RuleContext& ctx, Entity& e, std::optional<Aim> focus) {
    auto& mob = e.mob();
    auto& state = mob.edit_airborne();
    if (!focus) {
        state.charge = 0;
        return;
    }
    mob.yaw = mob.head_yaw;
    mob.pitch = 0;
    const auto p = e.position;
    if (mob.activity.unseen || square_distance(p, focus->feet) >= 64. * 64.) {
        if (state.charge > 0) --state.charge;
        return;
    }
    // In both captures the warning precedes visible charging by one
    // tick. The shot ends it and a further warning follows 50 ticks later.
    if (++state.charge == 10 && !mob.silent)
        ctx.record(TraceKind::level_event, contracts::block_of(p), 1015);
    if (state.charge != 20) return;
    state.charge = -40;
    const auto front = fireball_direction(mob.yaw, 0);
    const Vec3 muzzle{p.x + 4. * front.x, p.y + 2.5, p.z + 4. * front.z};
    const auto t = focus->feet;
    (void)launch_mob_fireball(ctx, e, muzzle, {t.x - muzzle.x, t.y + focus->middle - muzzle.y, t.z - muzzle.z});
}

void fire_small(RuleContext& ctx, Entity& e, HostileProfile profile, std::optional<Aim> focus) {
    auto& mob = e.mob();
    auto& state = mob.edit_airborne();
    if (!focus) {
        state.volley = state.next_shot = 0;
        return;
    }
    // Hold the last tick while line of sight or melee takes priority.
    const bool ready = state.next_shot <= 1;
    if (!ready) --state.next_shot;
    else if (!state.volley) state.next_shot = 0;
    if (mob.activity.unseen) return;
    const auto t = focus->feet, p = e.position;
    const auto distance = square_distance(p, t);
    if (distance < 4.) {
        mob.pitch = 0;
        if (focus->player && !mob.activity.attack_delay) {
            mob.activity.attack_delay = 20;
            hostile_swing(ctx, e, mob.activity.target, profile.attack);
        }
        return;
    }
    mob.pitch = std::clamp(mob.pitch, -10.f, 10.f);
    if (distance >= profile.follow * profile.follow || !ready) return;
    if (!state.volley) {
        state.volley = 1;
        state.next_shot = 60;
        return;
    }
    if (state.volley == 4) {
        state.volley = 0;
        state.next_shot = 100;
        return;
    }
    ++state.volley;
    state.next_shot = 6;
    // Spread is an estimate from the horizontal offsets of each
    // three-shot burst. The vertical component uses centre height,
    // although the actual projectile starts half a block above it.
    auto random = own_random(e);
    const double spread = 2.3 * std::sqrt(std::sqrt(distance));
    const auto noise = [&] {
        const auto first = random.next_double();
        return (first - random.next_double()) * spread;
    };
    const auto middle = p.y + profile.height * .5;
    const Vec3 aim{t.x - p.x + noise(), t.y + focus->middle - middle, t.z - p.z + noise()};
    keep_random(e, random);
    (void)launch_mob_fireball(ctx, e, {p.x, middle + .5, p.z}, aim);
}

void hover(Entity& e, HostileProfile profile, std::optional<Aim> focus, Vec3& v) {
    auto& m = e.mob();
    auto& state = m.edit_airborne();
    if (state.height_delay) --state.height_delay;
    if (!state.height_delay) {
        auto random = own_random(e);
        const auto first = random.next_float();
        state.height_offset = .5f + (first - random.next_float()) * 6.9f;
        state.height_delay = 100;
        keep_random(e, random);
    }
    if (!focus) return;
    const auto p = e.position;
    const auto t = focus->feet;
    if (t.y + focus->eyes > p.y + profile.eyes + state.height_offset)
        v.y += (.3f - v.y) * .3f;
    if (m.activity.unseen >= 5 || (!m.activity.unseen && square_distance(p, t) >= 4.)) return;
    // The first close approach from yaw zero to a player due north
    // faces east at 270 degrees, then turns to 180 degrees.
    auto delta = std::fmod(m.head_yaw - m.yaw, 360.f);
    if (delta >= 180.f) delta -= 360.f;
    if (delta < -180.f) delta += 360.f;
    m.yaw = std::fmod(m.yaw + std::clamp(delta, -90.f, 90.f), 360.f);
    if (m.yaw < 0) m.yaw += 360.f;
    const auto step = fireball_direction(m.yaw, 0);
    const auto speed = profile.speed * .02f * .98f;
    v.x += step.x * speed;
    v.z += step.z * speed;
}

void drift(RuleContext& ctx, Entity& e, HostileProfile profile, Vec3& v) {
    auto& m = e.mob();
    auto& state = m.edit_airborne();
    const auto p = e.position;
    const auto square = state.destination ? square_distance(p, *state.destination) : 0.;
    if (square < 1. || square > 3600.) {
        auto random = own_random(e);
        const auto offset = [&] { return (2.f * random.next_float() - 1.f) * 16.f; };
        const Vec3 next{p.x + offset(), p.y + offset(), p.z + offset()};
        keep_random(e, random);
        state.move_delay = 0;
        state.destination.reset();
        if (contracts::within_border(next) && next.y >= -200000. && next.y <= 200000.)
            state.destination = next;
    }
    if (state.move_delay) --state.move_delay;
    if (state.destination && !state.move_delay) {
        const auto goal = *state.destination;
        const auto length = std::sqrt(square_distance(p, goal));
        if (length < 1.) {
            state.destination.reset();
            return;
        }
        const Vec3 step{(goal.x - p.x) / length, (goal.y - p.y) / length, (goal.z - p.z) / length};
        // Test the entire four-block body on the way to the next
        // course. Unloaded columns obstruct a course, including its tip.
        for (int i = 1; i <= static_cast<int>(std::ceil(length)); ++i) {
            const auto d = std::min(static_cast<double>(i), length);
            const Vec3 center{p.x + d * step.x, p.y + d * step.y, p.z + d * step.z};
            if (!spawning::spawn_space(ctx, physics::box_at(center, profile.width, profile.height), true)) {
                state.destination.reset();
                return;
            }
        }
        auto random = own_random(e);
        state.move_delay = static_cast<std::uint8_t>(2 + random.next_int(5));
        keep_random(e, random);
        v.x += step.x * .1;
        v.y += step.y * .1;
        v.z += step.z * .1;
    }
    if (m.activity.target == contracts::PlayerKey{} && (v.x != 0. || v.z != 0.))
        m.yaw = m.head_yaw = arrow_angle(v.x, v.z) - 90.f;
}
} // namespace

void prepare_airborne_attack(RuleContext& ctx, Entity& e, HostileProfile profile, std::optional<Vec3> prey) {
    const auto focus = target(ctx, e, prey);
    if (e.kind == EntityKind::ghast) fire_large(ctx, e, focus);
    else fire_small(ctx, e, profile, focus);
}

void steer_airborne(RuleContext& ctx, Entity& e, HostileProfile profile,
                    std::optional<Vec3> prey, Vec3& velocity) {
    if (e.kind == EntityKind::ghast) drift(ctx, e, profile, velocity);
    else hover(e, profile, target(ctx, e, prey), velocity);
}
} // namespace circuit::gameplay::detail
