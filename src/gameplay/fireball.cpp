// SPDX-License-Identifier: AGPL-3.0-only
#include "fireball.hpp"
#include "guided.hpp"
#include <circuit/contracts/contact_position.hpp>
#include "wind_charge.hpp"
#include "block_ray.hpp"
#include "bell.hpp"
#include "creeper_hit.hpp"
#include "cart.hpp"
#include "dragon_hit.hpp"
#include "enderman.hpp"
#include "pottery.hpp"
#include "body_candidates.hpp"
#include "cow_breeding.hpp"
#include "fireball_actor.hpp"
#include "projectile_contact.hpp"
#include "projectile_vibration.hpp"
#include <circuit/gameplay/player.hpp>
#include <cmath>
#include "internal.hpp"

namespace circuit::gameplay::detail {
namespace {
contracts::EntityId emit_breath(RuleContext& ctx, const Entity& source, contracts::Vec3 center, DragonCloud mode) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !contracts::within_border(center) ||
        !ctx.world().contains_position_y(center.y) ||
        !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(center))) || !ctx.can_spawn_linked(1))
        return {};
    Entity cloud{EntityKind::area_effect_cloud};
    cloud.position = center;
    cloud.last_tick = ctx.now();
    cloud.seeded = true;
    cloud.own_random = source.own_random;
    auto& c = cloud.area_cloud();
    c.dragon_mode = mode;
    c.dragon_owner = mode == DragonCloud::impact ? source.fireball().owner : source.uuid;
    c.radius = mode == DragonCloud::impact ? 3.f : 5.f;
    if (!c.valid()) return {};
    const auto id = ctx.spawn_entity(cloud);
    record_spawn(ctx, id, cloud);
    return id;
}

using contracts::Vec3;

Vec3 unit(Vec3 v) noexcept {
    const auto norm = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!(norm >= 1.e-4) || !std::isfinite(norm)) return {};
    return {v.x / norm, v.y / norm, v.z / norm};
}

void advance(Entity& ball) {
    auto& shot = ball.fireball();
    auto& v = ball.velocity;
    const auto axis = unit(v);
    const double drag = ball.wind_charge() ? 1. : shot.in_water ? .8f :
                        ball.kind == EntityKind::wither_skull && shot.power ? .73f : .95f;
    v = {(v.x + axis.x * shot.acceleration) * drag, (v.y + axis.y * shot.acceleration) * drag,
         (v.z + axis.z * shot.acceleration) * drag};
    if (v == Vec3{}) return;
    // Fireballs face along a different axis than arrows. Bring the
    // previous yaw into the nearest revolution before interpolating.
    const auto yaw = arrow_angle(v.x, v.z) + 90.f;
    const auto pitch = arrow_angle(v.y, std::sqrt(v.x * v.x + v.z * v.z)) - 90.f;
    if (std::abs(shot.yaw) > 720.f) shot.yaw = std::fmod(shot.yaw, 360.f);
    while (yaw - shot.yaw < -180.f) shot.yaw -= 360.f;
    while (yaw - shot.yaw >= 180.f) shot.yaw += 360.f;
    shot.yaw += (yaw - shot.yaw) * .2f;
    shot.pitch += (pitch - shot.pitch) * .2f;
}

bool overlaps_owner(RuleContext& ctx, const Entity& ball, FireballActor owner) {
    const auto v = ball.velocity;
    const auto box = entity_box(ball).expand_towards(v.x, v.y, v.z).inflate(1., 1., 1.);
    if (owner.mob.value) {
        const auto* e = ctx.peek_entity(owner.mob);
        return e && box.intersects(entity_box(*e));
    }
    if (owner.player == contracts::PlayerKey{}) return false;
    const auto p = ctx.presence_of(owner.player);
    return p && box.intersects(player::body(p->position, ctx.player_pose(owner.player)));
}

Vec3 breath_center(RuleContext& ctx, Vec3 impact) {
    // An impact can settle on a nearby living target even if the
    // collision itself was with terrain.
    const auto close = [&](Vec3 v) {
        const auto dx = v.x - impact.x, dy = v.y - impact.y, dz = v.z - impact.z;
        return dx * dx + dy * dy + dz * dz < 16.;
    };
    const auto box = physics::box_at(impact, 1, 1).inflate(4, 2, 4);
    const auto p = contracts::block_of(impact);
    for (const auto id : body_candidates(ctx, {p.x - 4, p.y - 4, p.z - 4}, {p.x + 4, p.y + 4, p.z + 4})) {
        const auto* e = ctx.peek_entity(id);
        if (e && animal::accepts_arrow(*e) && close(e->position) && box.intersects(entity_box(*e)))
            return e->position;
    }
    for (const auto& presence : ctx.presences()) {
        if (presence.spectator || !close(presence.position)) continue;
        const auto* inv = ctx.peek_player(presence.player);
        if (inv && inv->avatar && !inv->avatar->living.dead && !inv->avatar->awaiting_credits &&
            box.intersects(player::body(presence.position, ctx.player_pose(presence.player))))
            return presence.position;
    }
    return impact;
}

void incendiary_contact(RuleContext& ctx, const Entity& source, const std::optional<projectile::Contact>& body,
                        const std::optional<BlockIntersection>& wall) {
    const auto at = source.position;
    const auto actor = fireball_actor(ctx, source.fireball().owner, at);
    const bool large = source.kind == EntityKind::fireball;
    if (body) {
        if (body->dragon_part) {
            damage_dragon(ctx, body->animal, large ? 6.f : 5.f, body->dragon_part == 1,
                          DragonImpact::fireball, actor.player, source.id);
        } else if (body->animal.value) {
            if (const auto* target = ctx.peek_entity(body->animal); target && (target->kind == EntityKind::minecart || target->kind == EntityKind::boat))
                cart::damage(ctx, body->animal, large ? 6.f : 5.f, cart::Impact::fire, &source);
            // Fire does not set off a crystal, though the blast of a fireball may.
            else if (!(target && target->kind == EntityKind::end_crystal) && !guided::intercept(ctx, body->animal) &&
                     !hit_decoration(ctx, body->animal, actor.player).has_value() &&
                     enderman::projectile(ctx, body->animal) == enderman::Dodge::ordinary)
                (void)direct_fireball_hit(ctx, source, body->animal, at, actor.player);
        } else direct_fireball_hit(ctx, source, body->player, at, actor);
    } else if (wall && !wall->border) {
        const auto v = source.velocity;
        bell::impact(ctx, wall->block, at, wall->axis, v);
        pottery::shatter(ctx, wall->block);
        // Mob griefing only governs a living non-player shooter here.
        // A dispenser or a player can ignite an empty adjacent cell.
        if (!large && (!actor.mob.value || ctx.game_rule("mobGriefing"))) {
            const auto face = wall->axis == 0 ? (v.x > 0 ? Direction::west : Direction::east) :
                              wall->axis == 1 ? (v.y > 0 ? Direction::down : Direction::up) :
                                                (v.z > 0 ? Direction::north : Direction::south);
            const auto cell = wall->block.relative(face);
            if (contracts::within_border(cell) && ctx.chunk_generation(contracts::chunk_of(cell)))
                crystal_fire(ctx, cell);
        }
    }
    // The explosion is independent of whether direct damage was
    // accepted. Shields and invulnerability do not defuse a fireball.
    if (large) detonate_fireball(ctx, source, actor.player);
}

void wind_contact(RuleContext& ctx, const Entity& source, const std::optional<projectile::Contact>& body,
                  const std::optional<BlockIntersection>& wall) {
    auto center = source.position;
    if (body) {
        const auto owner = fireball_actor(ctx, source.fireball().owner, center);
        if (body->animal.value) {
            const auto* target = ctx.peek_entity(body->animal);
            if (target && (target->kind == EntityKind::minecart || target->kind == EntityKind::boat))
                cart::damage(ctx, body->animal, 1.f, cart::Impact::ordinary, &source);
            else if (!guided::intercept(ctx, body->animal) && !hit_decoration(ctx, body->animal, owner.player).has_value() &&
                     enderman::projectile(ctx, body->animal) == enderman::Dodge::ordinary)
                (void)direct_fireball_hit(ctx, source, body->animal, center, owner.player);
        } else direct_fireball_hit(ctx, source, body->player, center, owner);
    } else if (wall) {
        // Keep the burst outside the face hit by a travelling charge.
        // Entity hits instead center on the intersection itself.
        const auto v = source.velocity;
        const double separation = wall->fraction == 0 ? .249 : .25;
        if (wall->axis == 0) center.x -= std::copysign(separation, v.x);
        else if (wall->axis == 1) center.y -= std::copysign(separation, v.y);
        else center.z -= std::copysign(separation, v.z);
        if (!wall->border) pottery::shatter(ctx, wall->block);
    }
    wind_pressure(ctx, source, center);
}

// A living hit is not a terminal event. A second target can be struck
// on a later turn, and a missing shooter leaves a harmless projectile.
void spit_step(RuleContext& ctx, Entity& e, Vec3 to, const std::optional<projectile::Contact>& body,
               const std::optional<BlockIntersection>& wall) {
    const auto id = e.id;
    const auto from = e.position;
    const auto v = e.velocity;
    auto& state = e.fireball();
    if (wall && !body) {
        if (!wall->border) {
            vibration::Projectile{e.uuid, {}, state.owner}.hit(ctx, wall->block);
            bell::impact(ctx, wall->block, wall->at, wall->axis, v);
            pottery::shatter(ctx, wall->block);
        }
        projectile::remove(ctx, id, wall->at, RemovalReason::despawned);
        return;
    }
    if (body && projectile::deflected(ctx, e, body->animal, state.yaw)) return;
    if (body) {
        const Vec3 at{from.x + v.x * body->fraction, from.y + v.y * body->fraction, from.z + v.z * body->fraction};
        const auto owner = fireball_actor(ctx, state.owner, at);
        vibration::Projectile{e.uuid, owner.player, state.owner}.contact(ctx, at);
        if (owner.living()) {
            Entity source = e;
            source.position = at;
            if (body->animal.value) {
                const auto* target = ctx.peek_entity(body->animal);
                if (target && (target->kind == EntityKind::minecart || target->kind == EntityKind::boat))
                    cart::damage(ctx, body->animal, 1.f, cart::Impact::ordinary, &source);
                else if (!guided::intercept(ctx, body->animal) && !hit_decoration(ctx, body->animal, owner.player).has_value() &&
                         enderman::projectile(ctx, body->animal) == enderman::Dodge::ordinary)
                    (void)direct_fireball_hit(ctx, source, body->animal, at, owner.player);
            } else direct_fireball_hit(ctx, source, body->player, at, owner);
        }
    }
    // An impact may append drops and move the projectile's backing record.
    auto* current = ctx.entity(id);
    if (!current) return;
    if (!contracts::within_border(to) || !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(to)))) {
        projectile::remove(ctx, id, from, RemovalReason::unloaded);
        return;
    }
    if (water_at(ctx, entity_box(*current)).inside || projectile::touches_blocks(ctx, entity_box(*current))) {
        projectile::remove(ctx, id, from, RemovalReason::despawned);
        return;
    }
    auto& flight = current->fireball();
    if (std::abs(flight.yaw) > 720.f) flight.yaw = std::fmod(flight.yaw, 360.f);
    projectile::aim(flight, v);
    current->velocity = {v.x * .99f, v.y * .99f - (flight.no_gravity ? 0. : .06), v.z * .99f};
    projectile::moved(ctx, id, from, to);
}

void guided_contact(RuleContext& ctx, const Entity& source, const std::optional<projectile::Contact>& body,
                    const std::optional<BlockIntersection>& wall) {
    const auto at = source.position;
    const auto actor = fireball_actor(ctx, source.fireball().owner, at);
    const bool skull = source.kind == EntityKind::wither_skull;
    const auto damage = skull ? (actor.living() ? 8.f : 5.f) : 4.f;
    if (body && body->dragon_part) {
        damage_dragon(ctx, body->animal, damage, body->dragon_part == 1, DragonImpact::fireball, actor.player, source.id);
    } else if (body && body->animal.value) {
        const auto id = body->animal;
        const auto* entity = ctx.peek_entity(id);
        if (entity && (entity->kind == EntityKind::boat || entity->kind == EntityKind::minecart))
            cart::damage(ctx, id, damage, cart::Impact::ordinary, &source);
        else if (!guided::intercept(ctx, id) && !hit_decoration(ctx, id, actor.player).has_value() &&
                 enderman::projectile(ctx, id) == enderman::Dodge::ordinary &&
                 direct_fireball_hit(ctx, source, id, at, actor.player))
            guided::struck(ctx, source, id, actor.mob);
    } else if (body) direct_fireball_hit(ctx, source, body->player, at, actor);
    else if (wall) {
        if (!skull) {
            const Vec3 next{source.position.x + source.velocity.x * (1. - wall->fraction),
                            source.position.y + source.velocity.y * (1. - wall->fraction),
                            source.position.z + source.velocity.z * (1. - wall->fraction)};
            const auto point = contracts::contact_position::encode(1, next) ? next : at;
            ctx.record(TraceKind::bullet_impact, contracts::block_of(point), source.id.value, 0,
                       contracts::contact_position::encode(1 + source.fireball().silent, point));
        }
        if (!wall->border) {
            bell::impact(ctx, wall->block, at, wall->axis, source.velocity);
            pottery::shatter(ctx, wall->block);
        }
    }
    if (skull) detonate_fireball(ctx, source, actor.player);
}

void dragon_contact(RuleContext& ctx, const Entity& source, Vec3 at) {
    const auto center = breath_center(ctx, at);
    ctx.record(TraceKind::level_event, contracts::block_of(at), 2006, !source.fireball().silent);
    (void)emit_breath(ctx, source, center, DragonCloud::impact);
}
} // namespace

void run_fireball(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    auto& state = e.fireball();
    const auto from = e.position;
    const bool bullet = e.kind == EntityKind::shulker_bullet;
    if (bullet && !ctx.difficulty()) return projectile::remove(ctx, id, from, RemovalReason::despawned);
    if (bullet) guided::advance(ctx, e);
    else if (e.kind != EntityKind::llama_spit) advance(e);
    if (!valid_velocity(e.velocity)) {
        // Unlike a fireball a summoned charge can accelerate without
        // drag. Never hand an unbounded segment to block traversal.
        projectile::remove(ctx, id, from, RemovalReason::unloaded);
        return;
    }
    const auto v = e.velocity;
    const Vec3 to{from.x + v.x, from.y + v.y, from.z + v.z};
    if (!state.launched || !state.left_owner) {
        const auto owner = fireball_actor(ctx, state.owner, from);
        if (!state.launched) {
            vibration::Projectile{e.uuid, owner.player, state.owner}.launch(ctx, from);
            state.launched = true;
        }
        if (!state.left_owner) state.left_owner = !overlaps_owner(ctx, e, owner);
    }
    const auto wall = flight_stop(ctx, from, to);
    const auto body = projectile::nearest_target(ctx, e, wall ? wall->fraction : 1.);
    if (e.kind == EntityKind::llama_spit) return spit_step(ctx, e, to, body, wall);
    if (body || wall) {
        const auto at = body ? Vec3{from.x + v.x * body->fraction, from.y + v.y * body->fraction,
                                     from.z + v.z * body->fraction} : wall->at;
        if (body && projectile::deflected(ctx, e, body->animal, state.yaw)) {
            state.acceleration *= .5;
            if (e.fireball_family() && e.kind != EntityKind::dragon_fireball && state.fire < 20) state.fire = 20;
            projectile::moved(ctx, id, from, at);
            return;
        }
        // An impact can spawn a cloud, drops or a second projectile.
        Entity source = e;
        source.position = at;
        const vibration::Projectile event{source.uuid, {}, state.owner};
        if (body) event.contact(ctx, at);
        else if (!wall->border) event.hit(ctx, wall->block);
        if (source.kind == EntityKind::dragon_fireball) dragon_contact(ctx, source, at);
        else if (bullet || source.kind == EntityKind::wither_skull) guided_contact(ctx, source, body, wall);
        else if (source.wind_charge()) wind_contact(ctx, source, body, wall);
        else incendiary_contact(ctx, source, body, wall);
        projectile::remove(ctx, id, at, RemovalReason::despawned);
        return;
    }
    // Without gravity it never comes back from beyond the entity heights.
    if (!contracts::within_border(to) || !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(to))) ||
        to.y != entity_height(ctx.world(), to.y)) {
        projectile::remove(ctx, id, from, RemovalReason::unloaded);
        return;
    }
    if (bullet) guided::redirect(ctx, e, to);
    state.in_water = !bullet && !e.wind_charge() && water_at(ctx, entity_box(e)).inside;
    if (state.in_water) state.fire = 0;
    else if (state.fire > 0) --state.fire;
    else if (ctx.bundle().protocol == 769 && state.fire == 0) state.fire = -1;
    if (e.fireball_family() && e.kind != EntityKind::dragon_fireball && state.fire < 20) state.fire = 20;
    projectile::moved(ctx, id, from, to);
}

static bool launch_ball(RuleContext& ctx, const Entity& shooter, EntityKind type, Vec3 muzzle, Vec3 direction) {
    if (shooter.uuid == entity::Uuid{} ||
        ctx.bundle().rules->id != contracts::portal_rules || !contracts::within_border(muzzle) ||
        !entity_level(ctx, muzzle.y) || !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(muzzle))) ||
        !ctx.can_spawn_linked(1)) return false;
    const auto v = unit(direction);
    if (v == Vec3{}) return false;
    Entity e{type};
    e.last_tick = ctx.now();
    e.seeded = true;
    e.own_random = shooter.own_random;
    e.position = muzzle;
    e.velocity = {v.x * .1, v.y * .1, v.z * .1};
    auto& shot = e.fireball();
    shot.owner = shooter.uuid;
    if (type == EntityKind::dragon_fireball) {
        shot.yaw = shooter.dragon().yaw;
        shot.pitch = shooter.dragon().pitch;
    } else {
        const auto& actor = shooter.mob();
        shot.yaw = actor.yaw;
        shot.pitch = actor.pitch;
        shot.fire = ctx.bundle().protocol == 769 ? -1 : 0;
        if (type == EntityKind::fireball) shot.power = actor.airborne().power;
        if (!actor.silent) ctx.record(TraceKind::level_event, contracts::block_of(shooter.position),
                                     type == EntityKind::fireball ? 1016 : 1018);
    }
    record_spawn(ctx, ctx.spawn_entity(e), e);
    return true;
}

bool launch_dragon_fireball(RuleContext& ctx, const Entity& dragon, Vec3 muzzle, Vec3 direction) {
    return dragon.kind == EntityKind::ender_dragon &&
           launch_ball(ctx, dragon, EntityKind::dragon_fireball, muzzle, direction);
}

bool launch_mob_fireball(RuleContext& ctx, const Entity& mob, Vec3 muzzle, Vec3 direction) {
    if (!mob.fire_mob() || !mob.mob().health || mob.mob().no_ai) return false;
    const auto kind = mob.kind == EntityKind::blaze ? EntityKind::small_fireball : EntityKind::fireball;
    return launch_ball(ctx, mob, kind, muzzle, direction);
}

contracts::EntityId launch_dragon_breath(RuleContext& ctx, const Entity& dragon, contracts::Vec3 center) {
    if (dragon.kind != EntityKind::ender_dragon || dragon.uuid == entity::Uuid{}) return {};
    return emit_breath(ctx, dragon, center, DragonCloud::perched);
}
} // namespace circuit::gameplay::detail
