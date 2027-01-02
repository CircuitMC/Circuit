// SPDX-License-Identifier: AGPL-3.0-only
#include "tread.hpp"
#include "catalyst.hpp"
#include "animal_attacker.hpp"
#include "wither_rose.hpp"
#include "animal_resistance.hpp"
#include "creature_targets.hpp"
#include "endermite.hpp"
#include "animal_impact.hpp"
#include "arrow_target.hpp"
#include "creature_fall.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/contracts/animal_health.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/animal_motion.hpp>
#include "hostile.hpp"
#include "internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;

bool persistent_endermite(const Entity& e) {
    return e.endermite().traits.persistent || e.animal_display().persistent;
}

void advance_magic(RuleContext& ctx, Entity& e) {
    auto active = e.animal_effects();
    auto& m = e.endermite();
    for (auto it = active.begin(); it != active.end();) {
        const auto& level = it->levels.front();
        const auto time = level.duration == effects::infinite
            ? static_cast<std::int32_t>(e.tick_count % 0x7fffffff) : level.duration;
        if (m.health && effects::acts(it->id, time, level.amplifier)) {
            if (it->id == 9) m.health = std::min(e.maximum_health(), m.health + 1.f);
            else if (it->id == 19 || (it->id == 18 && m.health > 1)) {
                const auto before = m.health;
                const bool guarded = m.hurt_time != 0;
                const auto prior = guarded ? prior_impact(e) : 0.f;
                if (prior < 1) {
                    const auto after = std::max(0.f, before - animal_damage(e, 1.f - prior));
                    const bool drop = !after && m.player_credit && ctx.game_rule("doMobLoot");
                    if (!drop || (ctx.final_ids() && ctx.can_spawn_linked(1))) {
                        m.health = after;
                        if (!after) {
                            m.activity = {.arrow_fire = m.activity.arrow_fire};
                            m.player_credit = 0;
                        }
                        note_hostile_hit(m.activity, 1);
                        if (!guarded) begin_endermite_hurt(m);
                        const auto source = it->id == 19 ? contracts::animal_arrow_event::wither : 0U;
                        arrow_sound_origin(ctx, e, e.position, {1.f, before, after, guarded}, source);
                        ctx.record(TraceKind::animal_magic_hurt, contracts::block_of(e.position), e.id.value,
                                   contracts::encode_animal_health(after), contracts::encode_animal_health(before));
                        const auto feet = e.position;
                        const bool planted = !after && roses::claimed(ctx, e);
                        if (!after && !catalysts::absorb(ctx, feet, 3) && drop) award_experience(ctx, feet, 3);
                        if (planted) roses::grow(ctx, feet);
                    }
                }
            }
        }
        if (effects::tick(*it).ended) it = active.erase(it);
        else ++it;
    }
    if (!e.set_splash_effects(std::move(active))) throw std::logic_error("invalid endermite effect tick");
}

// Movement clears fall distance on contact. Keep the opening distance
// until relocation has determined the final feet and any XP destination.
void land_endermite(RuleContext& ctx, EntityId id, double distance) {
    tread::land(ctx, id, distance);
    auto& body = *ctx.entity(id);
    auto& m = body.endermite();
    if (!m.health || m.hurt_time || water_at(ctx, entity_box(body)).inside) return;
    const auto points = creature_fall(ctx, body, distance, AnimalMotionEffects::read(body.animal_effects()).safe_fall_bonus());
    if (points <= 0) return;
    const auto before = m.health;
    const auto after = std::max(0.f, before - animal_damage(body, static_cast<float>(points)));
    const bool reward = !after && m.player_credit && ctx.game_rule("doMobLoot");
    if (reward && (!ctx.final_ids() || !ctx.can_spawn_linked(1)))
        throw std::overflow_error("cannot reserve endermite landing experience");
    m.health = after;
    begin_endermite_hurt(m);
    if (!after) {
        m.activity = {.arrow_fire = m.activity.arrow_fire};
        m.player_credit = 0;
    }
    note_hostile_hit(m.activity, static_cast<float>(std::min(8., points)));
    remember_impact(body, static_cast<float>(points));
    ctx.record(TraceKind::animal_fall_hurt, contracts::block_of(body.position), id.value,
               fall_health(body, after), contracts::encode_animal_health(before));
    const auto feet = body.position;
    const bool planted = !after && roses::claimed(ctx, body);
    if (!after && !catalysts::absorb(ctx, feet, 3) && reward) award_experience(ctx, feet, 3);
    if (planted) roses::grow(ctx, feet);
}

} // namespace

bool hit_endermite(RuleContext& ctx, const Entity& target, const Entity& projectile,
                   contracts::PlayerKey owner, Vec3 impact, float amount, BlastImpact blast) {
    auto body = target;
    auto& m = body.endermite();
    const bool guarded = m.hurt_time != 0;
    const float prior = guarded ? prior_impact(body) : 0.f;
    // A thrown egg, snowball or pearl makes a zero-point wound. A later
    // arrow can still add damage during those ten protection ticks.
    const auto loss = std::min(amount, 8.f);
    if (guarded && amount <= prior) return false;
    const auto before = m.health;
    m.health = std::max(0.f, before - animal_damage(body, amount - prior));
    const auto v = impact_direction(projectile, body, !guarded);
    if (!guarded) begin_endermite_hurt(m);
    if (!guarded && !blast.radial && projectile.kind != EntityKind::creeper && projectile.kind != EntityKind::end_crystal &&
        !stray_skull(ctx, projectile, blast)) {
        const auto speed = body.velocity;
        const auto force = damage::knock({speed.x, speed.y, speed.z}, .4f, v.x, v.z, body.on_ground);
        body.velocity = {force.x, force.y, force.z};
        if (projectile.kind == EntityKind::iron_golem) body.velocity.y += .4;
    }
    if (projectile.kind == EntityKind::small_fireball && m.activity.arrow_fire < 100) m.activity.arrow_fire = 100;
    if (projectile.kind == EntityKind::arrow) {
        const auto& arrow = projectile.arrow();
        if (!arrow.shot) return false;
        if (arrow.fire > 0 && m.activity.arrow_fire < 100) m.activity.arrow_fire = 100;
        const auto horizontal = std::hypot(v.x, v.z);
        if (arrow.shot->punch && horizontal >= 1e-4) {
            const auto boost = .6 * arrow.shot->punch / horizontal;
            body.velocity.x += v.x * boost;
            body.velocity.z += v.z * boost;
            body.velocity.y += .1;
        }
    }
    const auto live = ctx.presence_of(owner);
    if (live) m.player_credit = player_credit_ticks;
    const bool rewarded = m.player_credit != 0;
    if (!m.health) {
        m.activity = {.arrow_fire = m.activity.arrow_fire};
        m.player_credit = 0;
    } else if (!m.traits.no_ai && live && !live->spectator) {
        const auto* player = ctx.peek_player(owner);
        if (player && player->avatar && survival_like(player->avatar->game_mode) &&
            player->avatar->dimension == ctx.dimension() && !player->avatar->living.dead) {
            m.activity.target = owner;
            m.activity.victim = {};
            m.activity.unseen = m.activity.search_delay = m.activity.waypoint = 0;
        }
    }
    if (owner == contracts::PlayerKey{} && !blast.radial) targets::provoke(ctx, body, projectile);
    note_hostile_hit(m.activity, loss);
    remember_impact(body, amount);
    if (live) remember_attacker(body, owner, ctx.bundle());
    if (!valid_velocity(body.velocity) || entity_payload_fault(body)) return false;
    const bool drops = !m.health && rewarded && ctx.game_rule("doMobLoot");
    if (drops && (!ctx.final_ids() || !ctx.can_spawn_linked(1))) return false;
    auto& active = *ctx.entity(body.id);
    active.endermite() = m;
    remember_impact(active, body.animal_effect_profile().high_hit);
    assign_attacker(active, body.animal_attacker());
    if (m.health && projectile.kind == EntityKind::arrow) apply_arrow_effects(ctx, active, projectile);
    active.velocity = body.velocity;
    active.own_random = body.own_random;
    arrow_sound_origin(ctx, body, body.position, {amount, before, m.health, guarded}, 0, &projectile);
    const bool splash = magic_impact(projectile);
    const bool pierced = projectile.kind == EntityKind::arrow && projectile.arrow().shot && projectile.arrow().shot->piercing();
    record_mob_or_projectile(ctx, body, projectile, impact, owner, pierced, blast);
    ctx.record(splash ? TraceKind::animal_splash_hurt : TraceKind::endermite_projectile_hurt,
               contracts::block_of(body.position), body.id.value,
               contracts::encode_animal_health(m.health), contracts::encode_animal_health(before));
    if (!m.health && !catalysts::absorb(ctx, body.position, 3) && drops) award_experience(ctx, body.position, 3);
    return true;
}

void run_endermite(RuleContext& ctx, EntityId id, Entity& e) {
    auto& m = e.endermite();
    const auto remove = [&](RemovalReason reason) {
        ctx.record(TraceKind::entity_removed, contracts::block_of(e.position), id.value,
                   static_cast<std::uint64_t>(reason), reason == RemovalReason::hurt ? static_cast<std::uint64_t>(e.kind) : 0);
        ctx.remove_entity(id);
    };
    ++e.tick_count;
    // Persistence freezes age, but does not revive an already expired
    // creature. Check the signed disk value before incrementing it.
    const auto age = m.saved_lifetime();
    const bool keep = persistent_endermite(e);
    if (!ctx.difficulty() || age >= EndermitePayload::expires || (!keep && age == EndermitePayload::expires - 1)) {
        remove(RemovalReason::despawned);
        return;
    }
    if (!keep) m.set_lifetime(age + 1);
    if (m.traits.restored_hurt) --m.traits.restored_hurt;
    if (m.hurt_time && !--m.hurt_time) {
        m.activity.last_hit = 0;
        remember_impact(e, 0.f);
    }
    if (m.player_credit) --m.player_credit;
    if (m.health && !e.animal_effects().empty()) advance_magic(ctx, e);
    if (!m.health && ++m.death_time == 20) {
        remove(RemovalReason::hurt);
        return;
    }
    if (!m.traits.no_ai) m.pitch = 0;
    const auto size = creature_size(e);
    using Key = contracts::AttributeKey;
    const HostileProfile profile{.4f * size, .3f * size, static_cast<float>(e.attribute(Key::movement_speed, .25)), .13f * size,
                                 e.attribute(Key::follow_range, 16.), static_cast<float>(e.attribute(Key::attack_damage, 2.)), m.traits.no_ai, m.traits.no_gravity, keep};
    const bool alive = m.health > 0.f;
    if (alive && !sense_hostile(ctx, e, profile)) {
        remove(RemovalReason::despawned);
        return;
    }
    std::optional<Vec3> prey;
    if (alive) prey = targets::hunt(ctx, *ctx.entity(id), profile);
    if (const auto distance = walk_hostile(ctx, id, profile, alive, prey)) land_endermite(ctx, id, *distance);
}

} // namespace circuit::gameplay::detail
