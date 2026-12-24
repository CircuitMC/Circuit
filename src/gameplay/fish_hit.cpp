// SPDX-License-Identifier: AGPL-3.0-only
#include "fish_hit.hpp"
#include "animal_attacker.hpp"
#include "animal_impact.hpp"
#include "arrow_target.hpp"
#include "zombie_loot.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::TraceKind;

bool wound(RuleContext& ctx, const Entity& target, float amount, TraceKind type, std::uint32_t source,
           const Entity* projectile = nullptr, contracts::PlayerKey owner = {}, contracts::Vec3 impact = {},
           BlastImpact blast = {}) {
    const auto& opening = target.fish();
    if (!opening.health || (opening.invulnerable && !creative_arrow(ctx, projectile, owner)) ||
        !std::isfinite(amount) || amount < 0.f ||
        (opening.hurt_time && amount <= opening.last_hit)) return false;

    const bool guarded = opening.hurt_time != 0;
    const auto before = opening.health;
    auto body = target;
    auto& f = body.fish();
    // Protection compares the original points, even when resistance
    // absorbs the entire hit. A thrown egg can open a zero-point window.
    f.health = std::max(0.f, before - animal_damage(body, amount - f.last_hit));
    if (!f.health) f.activity = {};
    f.last_hit = amount;
    if (!guarded) {
        f.hurt_time = 10;
        f.restored_hurt = 0;
    }
    if (projectile) {
        const auto v = impact_direction(*projectile, body, !guarded);
        auto& speed = body.velocity;
        if (!guarded && !blast.radial && projectile->kind != EntityKind::creeper && !stray_skull(ctx, *projectile, blast)) {
            const auto force = damage::knock({speed.x, speed.y, speed.z}, .4f, v.x, v.z, body.on_ground);
            speed = {force.x, force.y, force.z};
        }
        if (projectile->kind == EntityKind::small_fireball && f.fire < 100) f.fire = 100;
        if (projectile->kind == EntityKind::arrow) {
            const auto& arrow = projectile->arrow();
            if (arrow.fire > 0 && f.fire < 100) f.fire = 100;
            if (f.health && arrow.shot && !arrow.shot->projectile.empty()) {
                LivingState list;
                list.effects = body.animal_effects();
                if (apply_arrow_effects(ctx, list, *projectile) && !body.set_splash_effects(std::move(list.effects)))
                    throw std::logic_error("invalid fish ammunition effects");
            }
            const auto horizontal = std::hypot(v.x, v.z);
            if (arrow.shot && arrow.shot->punch && horizontal >= 1e-4) {
                const auto boost = .6 * arrow.shot->punch / horizontal;
                speed.x += v.x * boost;
                speed.z += v.z * boost;
                speed.y += .1;
            }
        }
    }
    const bool live = owner != contracts::PlayerKey{} && ctx.presence_of(owner);
    const bool rewarded = live || f.player_credit;
    if (!f.health) f.player_credit = 0;
    else if (live) f.player_credit = player_credit_ticks;
    if (live) remember_attacker(body, owner, ctx.bundle());
    if (entity_payload_fault(body)) return false;

    std::optional<CreatureDrops> drops;
    if (!f.health && ctx.game_rule("doMobLoot")) {
        drops = preview_creature_drops(ctx, body, rewarded);
        if (!drops || !drops->can_emit(ctx)) return false;
    }
    auto& active = *ctx.entity(body.id);
    active.fish() = f;
    if (active.animal_effects() != body.animal_effects() && !active.set_splash_effects(body.animal_effects()))
        throw std::logic_error("invalid damaged fish");
    assign_attacker(active, body.animal_attacker());
    active.velocity = body.velocity;
    active.own_random = body.own_random;
    if (amount > 0) source |= resistance_flag(body);
    arrow_sound_origin(ctx, body, body.position, !f.health, guarded, source, projectile);
    if (projectile) {
        const bool pierced = projectile->kind == EntityKind::arrow && projectile->arrow().shot &&
                             projectile->arrow().shot->piercing();
        record_mob_or_projectile(ctx, body, *projectile, impact, owner, pierced, blast);
    }
    ctx.record(type, contracts::block_of(body.position), body.id.value,
               contracts::encode_animal_health(f.health), contracts::encode_animal_health(before));
    if (!f.health) finish_creature_death(ctx, body, body.position, drops ? &*drops : nullptr);
    return true;
}

} // namespace

bool hit_fish(RuleContext& ctx, const Entity& target, const Entity& projectile,
              contracts::PlayerKey owner, contracts::Vec3 impact, float amount, BlastImpact blast) {
    const auto type = magic_impact(projectile)
        ? TraceKind::animal_splash_hurt : TraceKind::fish_projectile_hurt;
    return wound(ctx, target, amount, type, 0, &projectile, owner, impact, blast);
}

void expose_fish(RuleContext& ctx, EntityId id, TraceKind type, float amount, std::uint32_t source) {
    const auto& target = *ctx.peek_entity(id);
    const auto& f = target.fish();
    if (!f.health || f.invulnerable || (f.hurt_time && amount <= f.last_hit)) return;
    if (!wound(ctx, target, amount, type, source))
        throw std::overflow_error("cannot prepare a fish wound and its drops");
}
} // namespace circuit::gameplay::detail
