// SPDX-License-Identifier: AGPL-3.0-only
#include "flock.hpp"
#include "entity_bearing.hpp"
#include "ground_walk.hpp"
#include "internal.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::flight {
using namespace contracts;
using namespace contracts::wildlife;
namespace {

bool voice(EntityKind kind) {
    using enum EntityKind;
    switch (kind) {
    case blaze: case bogged: case breeze: case creeper: case drowned:
    case elder_guardian: case ender_dragon: case endermite: case evoker: case ghast:
    case guardian: case hoglin: case husk: case illusioner: case magma_cube:
    case phantom: case piglin: case piglin_brute: case pillager: case ravager:
    case shulker: case silverfish: case cave_spider: case skeleton: case slime: case spider:
    case stray: case vex: case vindicator: case warden: case witch:
    case wither: case wither_skeleton: case zoglin: case zombie: case zombie_villager:
        return true;
    default: return false;
    }
}

void mimic(RuleContext& ctx, const Entity& parrot, Vec3 origin, LevelRandom& random, bool shoulder) {
    // One of its own asks the level at every tick, also when it is silent,
    // rides or has no mind (kinds_that_draw, boat_kinds).
    if (shoulder ? parrot.mob().silent || random.next_int(200) : ctx.random_int(400) || parrot.mob().silent) return;
    const auto box = physics::box_at(origin, .5, .9).inflate(20.,20.,20.);
    unsigned choices = 0;
    EntityKind selected{};
    for (const auto id : entities_intersecting(ctx, box)) {
        const auto* actor = ctx.peek_entity(id);
        if (!actor || !voice(actor->kind)) continue;
        if (actor->undead_family() && (!actor->undead().health || actor->undead().silent)) continue;
        if (actor->has_ground_body() && (!actor->hostile_mob().health || actor->hostile_mob().silent)) continue;
        if (!random.next_int(++choices))
            selected = actor->kind == EntityKind::cave_spider ? EntityKind::spider : actor->kind;
    }
    const auto tag = shoulder ? 0 : parrot.id.value;
    if (choices)
        ctx.record(TraceKind::parrot_imitate, block_of(origin), tag, std::to_underlying(selected));
    else if (shoulder || !random.next_int(2))
        ctx.record(TraceKind::parrot_call, block_of(origin), tag);
}

bool clear(RuleContext& ctx, BlockPos cell) {
    return within_border(cell) && ctx.world().contains_y(cell.y) && ctx.chunk_generation(chunk_of(cell)) &&
           ctx.block(cell).is_air();
}

Vec3 perch(BlockPos pos) {
    return {pos.x + .5, pos.y + .1, pos.z + .5};
}

void wander(RuleContext& ctx, Entity& actor, Flight& f, LevelRandom& r, bool water,
            std::optional<Vec3>& prey) {
    const auto pos = actor.position;
    if (prey) {
        f = {};
        return;
    }
    if (f.remaining) {
        const auto v = perch(f.goal);
        if (--f.remaining && clear(ctx, f.goal) && std::hypot(v.x - pos.x, v.y - pos.y, v.z - pos.z) > .4) {
            prey = v;
            return;
        }
        f = {};
    }
    if (actor.kind == EntityKind::parrot && actor.on_ground && !water && r.next_int(40)) return;
    const auto center = block_of(pos);
    for (unsigned i = 0; i < 6; ++i) {
        const int x = r.next_int(7), z = r.next_int(7);
        const int dx = x - r.next_int(7), dz = z - r.next_int(7);
        const int dy = water ? 1 + r.next_int(3) : r.next_int(6) - 2;
        const BlockPos goal{center.x + dx,center.y + dy,center.z + dz};
        if (!clear(ctx, goal)) continue;
        f.goal = goal;
        f.remaining = static_cast<std::uint8_t>(30 + r.next_int(50));
        prey = perch(goal);
        break;
    }
}

bool cling(RuleContext& ctx, Entity& actor, Bat& bat, LevelRandom& r, bool water) {
    const auto at = block_of(actor.position);
    const auto top = at.relative(Direction::up);
    const bool ceiling = ctx.world().contains_y(top.y) && is_solid(ctx.block(top));
    bool alert = water || !ceiling || actor.mob().hurt_time;
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const auto v = p.position;
        if (std::hypot(v.x - actor.position.x, v.y - actor.position.y, v.z - actor.position.z) < 4.) {
            alert = true;
            break;
        }
    }
    if (bat.hanging && alert) {
        bat.hanging = false;
        if (!actor.mob().silent) ctx.record(TraceKind::bat_takeoff, at, actor.id.value);
    }
    if (!bat.hanging && !alert && actor.position.y - at.y < .2 && !r.next_int(100)) bat.hanging = true;
    if (!bat.hanging) return false;
    bat.flight = {};
    actor.position.y = top.y - ground_body(actor).height;
    if (!r.next_int(200)) actor.mob().head_yaw = static_cast<float>(r.next_int(360));
    return true;
}
} // namespace

void chatter(RuleContext& ctx, Entity& parrot) {
    auto random = own_random(parrot);
    mimic(ctx, parrot, parrot.position, random, false);
    keep_random(parrot, random);
}

void on_shoulders(RuleContext& ctx, PlayerInventory& player) {
    if (!player.avatar || player.avatar->living.dead) return;
    for (auto& actor : player.shoulders) {
        auto random = own_random(actor);
        mimic(ctx, actor, player.avatar->position, random, true);
        keep_random(actor, random);
    }
}

void steer(RuleContext& ctx, Entity& actor, Vec3& v, bool water, std::optional<Vec3> prey) {
    const auto species = actor.kind;
    auto random = own_random(actor);
    auto& m = actor.mob();
    auto& p = m.edit_equipped().profile;
    Flight* state{};
    if (species == EntityKind::bat) {
        auto& bat = as<Bat>(p);
        if (cling(ctx, actor, bat, random, water)) {
            actor.velocity = v = {};
            keep_random(actor, random);
            return;
        }
        state = &bat.flight;
    } else if (species == EntityKind::parrot) {
        auto& bird = as<Parrot>(p);
        if (bird.sitting) {
            bird.flight = {};
            v = {v.x * .3, m.no_gravity ? v.y : std::max(v.y - .08, -.3), v.z * .3};
            keep_random(actor, random);
            return;
        }
        state = &bird.flight;
    } else state = &as<Bee>(p).flight;
    std::optional<Vec3> stop;
    if (species == EntityKind::bee && !water && ctx.bundle().rules->id == portal_rules) {
        const auto body = ground_body(actor);
        const GroundWalker self{static_cast<float>(body.width), static_cast<float>(body.height), .3f, 32.};
        stop = prey ? next_stop(ctx, actor, self, *prey, Medium::air) : last_leg(ctx, actor, self, Medium::air);
        const bool sent = prey || stop;
        if (sent) {
            as<Bee>(p).flight = {};
            keep_random(actor, random);
            if (stop) {
                glide(actor.position, *stop, .012, .012, m.yaw, v);
                m.head_yaw = m.yaw;
            }
            return;
        }
    } else cancel_roam(actor);
    wander(ctx, actor, *state, random, water, prey);
    keep_random(actor, random);
    if (!prey) {
        if (!m.no_gravity && species == EntityKind::parrot) v.y = std::max(v.y - .08, -.25);
        return;
    }
    const auto dx = prey->x - actor.position.x, dz = prey->z - actor.position.z;
    auto dy = prey->y - actor.position.y;
    const auto radius = std::hypot(dx,dz);
    if (species == EntityKind::parrot && !state->remaining && radius > 1.) dy += 1.;
    if (water) dy = std::max(1., dy);
    if (radius > .01) {
        m.yaw = m.head_yaw = arrow_angle(dx, dz) - 90.f;
        const double length = std::min(1., .8 / radius);
        if (!clear(ctx, block_of({actor.position.x + dx*length,actor.position.y + .25,
                                  actor.position.z + dz*length})) &&
            clear(ctx, block_of({actor.position.x,actor.position.y + 1.,actor.position.z}))) dy = 1.;
    }
    const auto speed = species == EntityKind::bat ? .5 : species == EntityKind::bee ? .3 : .4;
    const auto scale = speed / std::max(1., std::hypot(radius,dy));
    v.x += (dx*scale - v.x) * .35;
    v.z += (dz*scale - v.z) * .35;
    v.y += (std::clamp(dy*scale, -.25, .3) - v.y) * .5;
}
} // namespace circuit::gameplay::detail::flight
