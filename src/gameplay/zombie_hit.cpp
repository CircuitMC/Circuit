// SPDX-License-Identifier: AGPL-3.0-only
#include "reinforcements.hpp"
#include "animal_attacker.hpp"
#include "zombie.hpp"
#include "animal_environment.hpp"
#include "animal_impact.hpp"
#include "arrow_target.hpp"
#include "creature_targets.hpp"
#include "internal.hpp"
#include "zombie_combat.hpp"
#include "zombie_loot.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/damage.hpp>
#include <cmath>

namespace circuit::gameplay::detail {

bool hit_zombie(RuleContext& ctx, const Entity& target, const Entity& projectile,
                contracts::PlayerKey owner, contracts::Vec3 impact, float amount, BlastImpact blast) {
    auto body = target;
    auto& z = body.undead();
    const auto hp = z.health;
    const auto aim = aim_of(target);
    const auto fresh = !z.protected_hit();
    const bool splash = magic_impact(projectile);
    const auto live = ctx.presence_of(owner);
    const bool credit = live || z.player_credit;
    const bool bypass = z.invulnerable && creative_arrow(ctx, &projectile, owner);
    const bool stray = stray_skull(ctx, projectile, blast);
    const auto defense = impact_defense(ctx, target, projectile, owner, blast);
    if (!wound_zombie(body, amount, !splash && !stray && !sonic_impact(projectile), live.has_value(), bypass, false, defense))
        return false;
    if (live) remember_attacker(body, owner, ctx.bundle());

    const auto v = impact_direction(projectile, body, fresh);
    const auto scale = 1. - push_resistance(target);
    if (fresh && !blast.radial && projectile.kind != EntityKind::creeper && projectile.kind != EntityKind::end_crystal && !stray) {
        const auto speed = body.velocity;
        const auto impulse = damage::knock({speed.x, speed.y, speed.z}, .4f * scale, v.x, v.z, body.on_ground);
        body.velocity = {impulse.x, impulse.y, impulse.z};
        if (projectile.kind == EntityKind::iron_golem) body.velocity.y += .4 * scale;
    }
    if (projectile.kind == EntityKind::small_fireball && z.activity.arrow_fire < 100) z.activity.arrow_fire = 100;
    bool piercing{};
    if (projectile.kind == EntityKind::arrow) {
        const auto& arrow = projectile.arrow();
        if (!arrow.shot) return false;
        piercing = arrow.shot->piercing();
        if (arrow.fire > 0 && z.activity.arrow_fire < 100 && !animal::immune_to_fire(body.kind))
            z.activity.arrow_fire = 100;
        const auto horizontal = std::hypot(v.x, v.z);
        if (arrow.shot->punch && horizontal >= 1e-4 && scale > 0.) {
            const auto boost = .6 * arrow.shot->punch * scale / horizontal;
            body.velocity.x += v.x * boost;
            body.velocity.z += v.z * boost;
            body.velocity.y += .1;
        }
    }
    if (z.health && !z.no_ai && live && !live->spectator) {
        const auto* player = ctx.peek_player(owner);
        if (player && player->avatar && survival_like(player->avatar->game_mode) &&
            player->avatar->dimension == ctx.dimension() && !player->avatar->living.dead) {
            provoke_undead(body, owner);
        }
    } else if (owner == contracts::PlayerKey{} && !blast.radial) {
        targets::provoke(ctx, body, projectile);
    }
    if (z.activity.arrow_fire) animal::note_ignition(body);
    if (!valid_velocity(body.velocity) || entity_payload_fault(body)) return false;
    std::optional<CreatureDrops> drops;
    if (!z.health && ctx.game_rule("doMobLoot")) {
        const auto* user = live ? ctx.peek_player(owner) : nullptr;
        const auto* weapon = user && user->avatar && user->avatar->held <= 8 ?
            &user->slots[contracts::hotbar_first + user->avatar->held] : nullptr;
        drops = preview_weapon_drops(ctx, body, credit, nullptr, false, weapon, false);
        if (!drops || !drops->can_emit(ctx)) return false;
    }
    auto& active = *ctx.entity(body.id);
    apply_undead_wound(active, body);
    if (z.health && projectile.kind == EntityKind::arrow) apply_arrow_effects(ctx, active, projectile);
    active.velocity = body.velocity;
    active.own_random = body.own_random;
    arrow_sound_origin(ctx, body, body.position, {amount, hp, z.health, !fresh}, 0, &projectile);
    record_mob_or_projectile(ctx, body, projectile, impact, owner, piercing, blast);
    ctx.record(splash ? TraceKind::animal_splash_hurt :
               body.kind == EntityKind::zombie_villager ? TraceKind::zombie_villager_hurt :
               undead_variant(body.kind) ? TraceKind::undead_variant_projectile_hurt : TraceKind::hostile_projectile_hurt,
               contracts::block_of(body.position), body.id.value,
               contracts::encode_hostile_health(z.health), contracts::encode_hostile_health(hp));
    if (!z.health) finish_creature_death(ctx, body, body.position, drops ? &*drops : nullptr);
    call_reinforcements(ctx, body.id, live.has_value(), aim);
    return true;
}

} // namespace circuit::gameplay::detail
