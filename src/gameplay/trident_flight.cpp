// SPDX-License-Identifier: AGPL-3.0-only
#include "guided.hpp"
#include "pottery.hpp"
#include "projectile_vibration.hpp"
#include "bell.hpp"
#include "block_ray.hpp"
#include "enderman.hpp"
#include "dragon_hit.hpp"
#include "creeper_hit.hpp"
#include "cart.hpp"
#include "entity_travel.hpp"
#include "internal.hpp"
#include "piston_motion.hpp"
#include "precipitation.hpp"
#include "projectile_contact.hpp"
#include "trident_damage.hpp"
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/trident.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail {
namespace {
using namespace projectile;

struct Carrier {
    Vec3 eyes;
    physics::Aabb bounds;
    bool alive;
    double width{};
};

std::optional<Carrier> carrier(RuleContext& ctx, const TridentPayload& t) {
    if (t.ownerless) return {};
    if (t.owner != contracts::PlayerKey{}) {
        const auto* inv = ctx.peek_player(t.owner);
        if (!inv || !inv->avatar) return {};
        const auto& a = *inv->avatar;
        if (a.dimension != ctx.dimension() || a.awaiting_credits) return {};
        const bool alive = a.living.health > 0 && !a.living.dead && a.game_mode != 3;
        if ((!t.returning || alive) && !ctx.presence_of(t.owner)) return {};
        const auto pose = a.sleeping_at ? player::Stance{2} : ctx.player_pose(t.owner);
        auto eye = a.position;
        eye.y += player::tall(pose == 2 ? 0.2f : pose == 3 || pose == 4 ? 0.4f : pose == 5 ? 1.27f : 1.62f, pose);
        return Carrier{eye, player::body(a.position, pose), alive};
    }
    const auto* mob = ctx.find_drowned(t.mob_owner);
    if (!mob) return {};
    auto eye = mob->position;
    eye.y += mob->zombie().eyes();
    const auto width = entity_descriptor(mob->kind)->width * (mob->zombie().baby ? .5 : 1.);
    return Carrier{eye, entity_box(*mob), mob->zombie().health > 0, width};
}

void burn(RuleContext& ctx, Vec3 pos, std::int32_t& fire, bool flying) {
    const bool early = !flying || ctx.bundle().rules->lava == contracts::LavaContact::after_move;
    arrow_in_fire(ctx, pos, fire, early);
    if (flying && fire > 0) --fire;
    const auto box = physics::box_at(pos, .5, .5);
    if (!early && in_lava(ctx, box)) fire = std::max(fire, 300);
    if (water_at(ctx, box).inside) fire = !flying && ctx.bundle().protocol == 769 ? -1 : 0;
    if (fire > 0 && climate::rain_at(ctx, contracts::block_of(pos))) fire = ctx.bundle().protocol == 769 ? -1 : 0;
}

bool covered(RuleContext& ctx, Vec3 p) {
    const auto cell = contracts::block_of(p);
    if (!ctx.world().contains_y(cell.y)) return false;
    const auto block = ctx.block(cell);
    if (block.is_unloaded()) return false;
    std::vector<registry::Box> room;
    for (const auto& b : boxes_struck(ctx, cell, block, room)) {
        if (p.x >= cell.x + b.min_x && p.x < cell.x + b.max_x &&
            p.y >= cell.y + b.min_y && p.y < cell.y + b.max_y &&
            p.z >= cell.z + b.min_z && p.z < cell.z + b.max_z) return true;
    }
    return false;
}

void resting(RuleContext& ctx, EntityId id, Entity& e, std::uint8_t loyalty) {
    auto& t = e.trident();
    const auto p = e.position;
    if (!touches_blocks(ctx, physics::Aabb{p.x, p.y, p.z, p.x, p.y, p.z}.inflate(.06, .06, .06))) {
        t.in_ground = false;
        t.life = 0;
        t.embedded_ticks = 0;
        auto random = own_random(e);
        e.velocity.x *= random.next_float() * .2f;
        e.velocity.y *= random.next_float() * .2f;
        e.velocity.z *= random.next_float() * .2f;
        keep_random(e, random);
        return;
    }
    burn(ctx, p, t.fire, false);
    if (t.embedded_ticks < 5) ++t.embedded_ticks;
    if ((!loyalty || t.pickup != 1) && ++t.life >= arrow_despawn_life)
        remove(ctx, id, p, RemovalReason::despawned);
}

void home(RuleContext& ctx, EntityId id, Entity& e, const Carrier& owner, std::uint8_t loyalty) {
    auto& t = e.trident();
    const auto p = e.position;
    const Vec3 d{owner.eyes.x - p.x, owner.eyes.y - p.y, owner.eyes.z - p.z};
    const double length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (!owner.alive) {
        const auto returned = t.pickup == 1 ? t.projectile : ItemStack{};
        auto random = own_random(e);
        remove(ctx, id, p, RemovalReason::despawned);
        if (!returned.empty()) {
            const Vec3 drop{p.x, p.y + .1f, p.z};
            const Vec3 velocity{random.next_double() * .2 - .1, .2, random.next_double() * .2 - .1};
            spawn_dropped(ctx, contracts::block_of(drop), drop, velocity, returned, 10);
        }
        return;
    }
    if (t.mob_owner != entity::Uuid{} && length < 1. + owner.width) {
        remove(ctx, id, p, RemovalReason::despawned);
        return;
    }
    // The acceleration uses the original separation. Only after measuring
    // it does the trident receive its independent vertical correction.
    const auto accelerate = [length, loyalty](double speed, double delta) {
        return .95 * speed + (length < .0001 ? 0. : delta / length * (.05 * loyalty));
    };
    const Vec3 v{accelerate(e.velocity.x, d.x), accelerate(e.velocity.y, d.y), accelerate(e.velocity.z, d.z)};
    const Vec3 to{p.x + v.x, p.y + d.y * .015 * loyalty + v.y, p.z + v.z};
    if (!t.returning) projectile_sound(ctx, TraceKind::trident_return_sound, id, p, 1.f);
    t.returning = true;
    t.launched = true;
    aim(t, {-v.x, v.y, -v.z});
    e.velocity = {v.x * .99f, v.y * .99f, v.z * .99f};
    burn(ctx, to, t.fire, true);
    moved(ctx, id, p, to);
}

void hit_body(RuleContext& ctx, EntityId id, Entity& e, Contact contact) {
    const auto v = e.velocity;
    const auto p = e.position;
    const double f = contact.fraction;
    const Vec3 at{p.x + f * v.x, p.y + f * v.y, p.z + f * v.z};
    if (deflected(ctx, e, contact.animal, e.trident().yaw)) {
        constexpr double drag = .99f;
        e.velocity = {e.velocity.x * drag, e.velocity.y * drag - arrow_pull(e), e.velocity.z * drag};
        burn(ctx, at, e.trident().fire, true);
        moved(ctx, id, p, at);
        return;
    }
    e.trident().dealt_damage = true;
    vibration::Projectile{e.uuid, e.trident().owner, e.trident().mob_owner}.contact(ctx, at);
    // Resistance, immunity and a successful block still consume the hit.
    const bool channel = trident_attributes(e.trident().projectile, ctx.data()).channeling;
    const auto owner = e.trident().owner;
    std::optional<Vec3> strike;
    if (contact.animal.value) {
        // A successful dodge consumes the trident's one live hit, but
        // neither reverses velocity nor emits the ordinary impact cue.
        const auto action = enderman::projectile(ctx, contact.animal);
        if (action == enderman::Dodge::escaped) {
            auto& live = *ctx.entity(id);
            live.velocity = {v.x * .99f, v.y * .99f - arrow_pull(live), v.z * .99f};
            burn(ctx, at, live.trident().fire, true);
            moved(ctx, id, p, at);
            return;
        }
        if (const auto* target = ctx.peek_entity(contact.animal); target && action == enderman::Dodge::ordinary) {
            const auto feet = target->position;
            if (contact.dragon_part) {
                if (target->dragon().perched()) e.trident().fire = std::max(20, e.trident().fire);
                if (damage_dragon(ctx, contact.animal, 8.f, contact.dragon_part == 1,
                                  DragonImpact::trident, e.trident().owner, id)) strike = feet;
            } else if ((target->kind == EntityKind::minecart || target->kind == EntityKind::boat)) {
                const auto cause = e.trident().fire > 0 ? cart::Impact::fire : cart::Impact::ordinary;
                if (cart::damage(ctx, contact.animal, 8.f, cause, &e)) strike = feet;
            } else if (guided::intercept(ctx, contact.animal)) {
                strike = feet;
            } else {
                const auto crystal = hit_decoration(ctx, contact.animal, e.trident().owner);
                if (crystal ? *crystal : hit_trident_creature(ctx, *target, e, at)) strike = feet;
            }
        }
    } else {
        const auto target = ctx.presence_of(contact.player);
        if (hit_trident_player(ctx, contact.player, e, at) && target) strike = target->position;
    }
    if (channel && strike && channeling_sky(ctx, contracts::block_of(*strike)))
        spawn_lightning(ctx, *strike, false, false, owner);
    auto* live = ctx.entity(id);
    if (!live) return;
    auto& t = live->trident();
    auto random = own_random(*live);
    t.yaw += 180.f + 20.f * random.next_float() - 10.f;
    if (t.yaw > 360.f) t.yaw -= 360.f;
    keep_random(*live, random);
    live->velocity = {-v.x * .01 * .99f, -v.y * .1 * .99f - arrow_pull(*live), -v.z * .01 * .99f};
    if (!live->extra(EntityExtras::silent)) projectile_sound(ctx, TraceKind::trident_hit_sound, id, at, 1.f);
    burn(ctx, at, t.fire, true);
    moved(ctx, id, p, at);
}

void step(RuleContext& ctx, EntityId id, Entity& e) {
    auto& t = e.trident();
    ++e.tick_count;
    if (t.shake) --t.shake;
    // A fresh 769 summon has Fire:0s until its first dry turn.
    // The burn step still handles water, flames and lava at the new position.
    if (t.ownerless && !t.fire && ctx.bundle().protocol == 769) t.fire = -1;
    if (t.embedded_ticks == 5) t.dealt_damage = true;
    if (!t.returning && !t.in_ground && covered(ctx, e.position)) {
        t.in_ground = true;
        if (t.launched) t.shake = 6;
        if (ctx.bundle().protocol == 772) e.velocity = {};
    }
    const auto loyalty = t.in_ground || t.dealt_damage ? trident_attributes(t.projectile, ctx.data()).loyalty : 0;
    if (loyalty && t.dealt_damage) {
        if (auto owner = carrier(ctx, t)) {
            home(ctx, id, e, *owner, loyalty);
            return;
        }
        // A disconnected player is not a dead player. A trident already
        // returning coasts through walls until its owner is available again.
        if (t.returning) {
            const auto p = e.position;
            const auto v = e.velocity;
            const Vec3 to{p.x + v.x, p.y + v.y, p.z + v.z};
            aim(t, {-v.x, v.y, -v.z});
            e.velocity = {v.x * .99f, v.y * .99f, v.z * .99f};
            burn(ctx, to, t.fire, true);
            moved(ctx, id, p, to);
            return;
        }
    }
    if (t.in_ground) {
        resting(ctx, id, e, loyalty);
        return;
    }
    const bool first = !t.launched;
    t.launched = true;
    const auto start = e.position;
    const auto v = e.velocity;
    aim(t, v);
    const Vec3 to{start.x + v.x, start.y + v.y, start.z + v.z};
    const auto hit = flight_stop(ctx, start, to);
    const vibration::Projectile emitter{e.uuid, t.owner, t.mob_owner};
    if (first) emitter.launch(ctx, hit ? hit->at : to);
    if (!t.dealt_damage) {
        if (auto contact = nearest_target(ctx, e, hit ? hit->fraction : 1.)) {
            hit_body(ctx, id, e, *contact);
            return;
        }
    }
    if (hit && !hit->border) {
        emitter.hit(ctx, hit->block);
        const auto at = embedded_point(hit->at, v);
        bell::impact(ctx, hit->block, hit->at, hit->axis, v);
        e.velocity = {};
        t.in_ground = true;
        t.shake = 7;
        t.last_impact = ctx.block(hit->block);
        t.life = 0;
        t.embedded_ticks = 0;
        auto random = own_random(e);
        const float pitch = 1.2f / (.9f + random.next_float() * .2f);
        keep_random(e, random);
        const bool channel = lightning_rod(t.last_impact) &&
                             trident_attributes(t.projectile, ctx.data()).channeling && channeling_sky(ctx, hit->block);
        const bool burning = t.fire > 0, silent = e.extra(EntityExtras::silent);
        const auto thrower = t.mob_owner != entity::Uuid{} ? t.mob_owner : entity::Uuid{t.owner.hi, t.owner.lo};
        if (channel) {
            spawn_lightning(ctx, hit->at, false, false, t.owner);
            projectile_sound(ctx, TraceKind::trident_thunder_sound, id, hit->at, 1.f);
        }
        pottery::shatter(ctx, hit->block, true);
        if (!silent) projectile_sound(ctx, TraceKind::trident_ground_sound, id, at, pitch);
        burn(ctx, at, ctx.entity(id)->trident().fire, true);
        moved(ctx, id, start, at);
        if (burning && is_tnt(ctx.block(hit->block))) prime_by_fire(ctx, hit->block, thrower);
        target_hit(ctx, hit->block, hit->at, hit->axis, true, EntityKind::trident, emitter.player);
        dripleaf_hit(ctx, hit->block);
        return;
    }
    // The world border throws it back like an arrow.
    const double kept = hit ? -.1 : 1.;
    const auto end = hit ? hit->at : to;
    if (!travel::leaving(ctx, e, start, end)) e.velocity = {kept * v.x * .99f, kept * v.y * .99f - arrow_pull(e), kept * v.z * .99f};
    burn(ctx, end, t.fire, true);
    moved(ctx, id, start, end);
}
} // namespace

void run_trident(RuleContext& ctx, EntityId id, Entity& e) {
    step(ctx, id, e);
    if (const auto* live = ctx.peek_entity(id)) {
        const auto& t = live->trident();
        if (!t.left_owner && t.launched) {
            const auto owner = carrier(ctx, t);
            if (!owner || !entity_box(*live).intersects(owner->bounds)) ctx.entity(id)->trident().left_owner = true;
        }
        entity_inside(ctx, *live);
    }
}
} // namespace circuit::gameplay::detail
