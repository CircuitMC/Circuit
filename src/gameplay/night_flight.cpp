// SPDX-License-Identifier: AGPL-3.0-only
#include "night_flight.hpp"
#include "animal_environment.hpp"
#include "focus.hpp"
#include "hostile.hpp"
#include "internal.hpp"
#include "precipitation.hpp"
#include <circuit/contracts/cauldron_contact.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::night_flight {
using namespace contracts;

void sunlight(RuleContext& ctx, Entity& body) {
    if (ctx.dimension() != DimensionId::overworld) return;
    auto& fire = body.mob().activity.arrow_fire;
    const auto sky = ctx.sky();
    const auto feet = body.position;
    const auto pos = block_of({feet.x, feet.y + ground_body(body).eyes, feet.z});
    if (pos.y < ctx.world().min_y || (ctx.world().contains_y(pos.y) && ctx.sky_light(pos) < 15)) return;
    if (water_at(ctx, entity_box(body)).inside || (sky.raining && climate::rain_at(ctx, pos))) {
        fire = 0;
        return;
    }
    if (sky.darken >= 4 || body.frozen_ticks) return;
    auto r = own_random(body);
    const bool exposed = r.next_float() < .04f;
    keep_random(body, r);
    if (!exposed) return;
    if (!fire) ctx.record(TraceKind::cauldron_contact, block_of(feet), body.id.value, 0,
                          cauldron_event::payload(cauldron_event::Action::creature_ignited, feet));
    fire = std::max<std::uint16_t>(fire, 160);
    animal::note_ignition(body);
}

namespace {
constexpr auto radians = std::numbers::pi / 180.;

bool frightened(RuleContext& ctx, const Entity& actor) {
    bool hiss{};
    for (auto id : entities_intersecting(ctx, entity_box(actor).inflate(16., 16., 16.))) {
        const auto* cat = ctx.peek_entity(id);
        if (!cat || cat->kind != EntityKind::cat || !cat->mob().health) continue;
        if (!cat->mob().silent)
            ctx.record(TraceKind::cat_hiss, block_of(cat->position), id.value);
        hiss = true;
    }
    return hiss;
}

Vec3 circle(RuleContext& ctx, Entity& actor, AimState& a, BlockPos home, LevelRandom& r) {
    if (!a.radius) {
        a.orbit = r.next_float() * 360.f;
        a.radius = 5.f + 10.f * r.next_float();
        a.height = -4.f + 9.f * r.next_float();
        a.clockwise = r.next_int(2);
    }
    const auto goal = [&] {
        return Vec3{home.x + .5 + a.radius * std::cos(a.orbit * radians),
                    home.y + double(a.height), home.z + .5 + a.radius * std::sin(a.orbit * radians)};
    };
    const auto waypoint = goal();
    const auto p = actor.position;
    const auto feet = block_of(p);
    const auto solid = [&](int y) {
        BlockPos b{feet.x, y, feet.z};
        return ctx.world().contains_y(y) && !ctx.block(b).is_air();
    };
    if (!r.next_int(350)) a.height = r.next_float() * 9.f - 4.f;
    if (waypoint.y < p.y && solid(feet.y - 1)) a.height = std::max(1.f, a.height);
    if (waypoint.y > p.y && solid(feet.y + 1)) a.height = std::min(-1.f, a.height);
    if (!r.next_int(250) && ++a.radius > 15.f) {
        a.radius = 5.f;
        a.clockwise = !a.clockwise;
    }
    if (std::hypot(waypoint.x - p.x, waypoint.y - p.y, waypoint.z - p.z) < 2. ||
        !r.next_int(450))
        a.orbit = std::remainder(a.orbit + (a.clockwise ? 15.f : -15.f), 360.f);
    return goal();
}
} // namespace

Vec3 turn(RuleContext& ctx, EntityId id) {
    auto& actor = *ctx.entity(id);
    auto& m = actor.mob();
    auto& gear = m.edit_equipped();
    auto& home = std::get<PhantomData>(gear.profile.data).anchor;
    if (!home || *home == BlockPos{}) home = block_of(actor.position);
    auto& a = gear.aim.edit();
    auto& delay = a.delay[0];
    auto r = own_random(actor);
    const auto here = block_of(actor.position);
    if (!delay && !a.target[0] && actor.tick_count == 1) delay = 20;
    if (delay) --delay;
    const auto prey = focus::select(ctx, actor, a.target[0], 64., !delay);
    if (!prey) {
        if (a.target[0]) {
            home = here;
            a.target[0] = {};
            a.swooping = false;
            a.radius = 0;
            delay = 0;
        }
        if (!delay) delay = 60;
    } else {
        const auto high = [&] {
            auto above = block_of(prey->feet);
            above.y += 20 + r.next_int(20);
            home = above;
        };
        if (prey->identity != a.target[0]) {
            a.target[0] = prey->identity;
            a.swooping = false;
            delay = 10;
            high();
        } else if (!a.swooping && !delay) {
            a.swooping = true;
            high();
            if (!m.silent) ctx.record(TraceKind::phantom_swoop, here, id.value);
        }
        if (a.swooping) {
            const auto person = a.target[0].identity;
            const auto box = player::body(prey->feet, ctx.player_pose(person));
            const bool flee = frightened(ctx, actor);
            const bool contact = !flee && !m.hurt_time && entity_box(actor).inflate(.2, .2, .2).intersects(box);
            if (!flee && !m.hurt_time && !contact) {
                keep_random(actor, r);
                return prey->at(prey->height * .5);
            }
            a.swooping = false;
            a.radius = 0;
            delay = static_cast<std::uint16_t>((4 + r.next_int(8)) * 20);
            if (flee) {
                a.target[0] = {};
                delay = 60;
            }
            const auto next = circle(ctx, actor, a, *home, r);
            keep_random(actor, r);
            if (contact) {
                const auto source = actor;
                hostile_swing(ctx, source, person, ground_body(source).attack);
                if (!source.mob().silent) ctx.record(TraceKind::phantom_bite, here, id.value);
            }
            return next;
        }
    }
    const auto next = circle(ctx, actor, a, *home, r);
    keep_random(actor, r);
    return next;
}

void wall(Entity& actor) {
    auto& m = actor.mob();
    auto& a = m.edit_equipped().aim.edit();
    a.orbit = std::remainder(a.orbit + 90.f, 360.f);
    m.yaw = m.head_yaw = std::remainder(m.yaw + 180.f, 360.f);
    if (a.swooping) {
        a.swooping = false;
        a.delay[0] = 80;
    }
}

void steer(Entity& actor, Vec3& v, Vec3 waypoint) {
    auto& m = actor.mob();
    const auto p = actor.position;
    const auto x = waypoint.x - p.x, y = waypoint.y - p.y, z = waypoint.z - p.z;
    const auto flat = std::hypot(x, z);
    const auto turn = flat < .0001 ? 0. : std::remainder(std::atan2(-x, z) / radians - m.yaw, 360.);
    m.yaw = m.head_yaw = static_cast<float>(std::remainder(m.yaw + std::clamp(turn, -4., 4.), 360.));
    m.pitch = static_cast<float>(-std::atan2(y, flat) / radians);
    const auto speed = std::hypot(v.x, v.y, v.z);
    const auto diving = m.equipped().aim.read().swooping;
    const auto goal = std::abs(turn) < 5. ? (diving ? 1.8 : .8) : .2;
    const auto next = std::max(.1, speed + std::clamp(goal - speed, -.025, .025));
    const auto horizontal = next * std::cos(m.pitch * radians);
    v.x = std::lerp(v.x, -std::sin(m.yaw * radians) * horizontal, .2);
    v.z = std::lerp(v.z, std::cos(m.yaw * radians) * horizontal, .2);
    v.y = std::lerp(v.y, -std::sin(m.pitch * radians) * next, .2);
}
} // namespace circuit::gameplay::detail::night_flight
