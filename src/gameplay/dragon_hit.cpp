// SPDX-License-Identifier: AGPL-3.0-only
#include "dragon_hit.hpp"
#include "dragon_strategy.hpp"
#include "end_arena.hpp"
#include "internal.hpp"
#include <bit>

namespace circuit::gameplay::detail {
using contracts::TraceKind;

void dragon_phase(RuleContext& ctx, Entity& actor, DragonPhase next) {
    auto& d = actor.dragon();
    if (d.phase == next) return;
    if (d.phase == DragonPhase::breath) retire_breath(ctx, actor);
    ctx.record(TraceKind::dragon_phase, contracts::block_of(actor.position), actor.id.value,
               static_cast<unsigned>(d.phase), static_cast<unsigned>(next));
    d.phase = next;
    d.phase_ticks = d.attack_ticks = 0;
    d.has_waypoint = false;
    d.waypoint = {};
    if (next == DragonPhase::land || next == DragonPhase::takeoff) d.breath_count = 0;
    if (next != DragonPhase::charge && next != DragonPhase::strafe) d.target = {};
}

bool damage_dragon(RuleContext& ctx, EntityId target, float amount, bool head, DragonImpact impact,
                   contracts::PlayerKey attacker, EntityId source) {
    auto* entity = ctx.entity(target);
    if (!entity || entity->kind != EntityKind::ender_dragon || !(amount > 0) || !std::isfinite(amount))
        return false;
    auto& d = entity->dragon();
    if (d.health <= 0 || d.phase == DragonPhase::dying) return false;
    if (d.invulnerable) {
        const auto* p = attacker == contracts::PlayerKey{} ? nullptr : ctx.peek_player(attacker);
        if (!p || !p->avatar || p->avatar->game_mode != 1) return false;
    }
    const bool missile = impact == DragonImpact::arrow || impact == DragonImpact::trident ||
                         impact == DragonImpact::fireball;
    if (missile && d.perched()) return false;
    // A dispenser arrow is spent on a flying dragon but deals no damage.
    if (missile && attacker == contracts::PlayerKey{}) return true;
    if (!head) amount = amount * .25f + std::min(amount, 1.f);
    if (amount < .01f) return false;
    const float raw = amount;
    const bool fresh = d.invulnerable_time <= 10;
    if (!fresh) {
        if (amount <= d.last_damage) return false;
        amount -= d.last_damage;
    } else {
        d.hurt_time = 10;
        d.invulnerable_time = 20;
    }
    d.last_damage = raw;
    if (attacker != contracts::PlayerKey{}) {
        d.hurt_stamp = static_cast<std::int32_t>(entity->tick_count);
        if (ctx.bundle().protocol == 772) {
            d.last_player = d.last_mob = {attacker.hi, attacker.lo};
            d.player_memory = 100;
            d.mob_elapsed = 0;
        }
    }
    const float before = d.health;
    d.health = std::max(0.f, before - amount);
    const bool dying = d.health <= 0 && !d.perched();
    if (dying) d.health = 1.f;
    if (fresh && (missile || impact == DragonImpact::melee)) {
        double x{}, z{};
        if (missile) {
            if (const auto* shot = ctx.peek_entity(source)) {
                x = shot->velocity.x;
                z = shot->velocity.z;
            }
        } else if (const auto owner = ctx.presence_of(attacker)) {
            x = entity->position.x - owner->position.x;
            z = entity->position.z - owner->position.z;
        }
        const auto distance = std::hypot(x, z);
        if (distance > 1.e-5) {
            auto& v = entity->velocity;
            v.x = v.x * .5 + .4 * x / distance;
            v.z = v.z * .5 + .4 * z / distance;
        }
    }
    if (missile)
        ctx.record(TraceKind::dragon_shooter, contracts::block_of(entity->position), attacker.hi, attacker.lo, source.value);
    ctx.record(TraceKind::dragon_hurt, contracts::block_of(entity->position), target.value,
               (std::uint64_t(impact) << 32) | std::bit_cast<std::uint32_t>(d.health), source.value);
    if (fresh && !d.silent) {
        const auto p = entity->position;
        const auto eighths = [](double x) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(x * 8)); };
        auto rng = own_random(*entity);
        const float first = rng.next_float();
        const float pitch = 1.f + (first - rng.next_float()) * .2f;
        keep_random(*entity, rng);
        ctx.record(TraceKind::dragon_sound, contracts::block_of(p), d.health <= 0 ? 1 : 0,
                   (std::uint64_t{eighths(p.x)} << 32) | eighths(p.y),
                   (std::uint64_t{eighths(p.z)} << 32) | std::bit_cast<std::uint32_t>(pitch));
    }
    if (!d.health) {
        if (d.phase == DragonPhase::breath) retire_breath(ctx, *entity);
        ctx.record(TraceKind::dragon_death, contracts::block_of(entity->position), target.value, 0, d.silent);
    }
    if (dying) dragon_phase(ctx, *entity, DragonPhase::dying);
    else if (d.perched()) {
        d.perched_damage += before - d.health;
        if (d.perched_damage >= 50.f) {
            d.perched_damage = 0;
            if (d.health > 0) dragon_phase(ctx, *entity, DragonPhase::takeoff);
        }
    }
    return true;
}

void dragon_lost_crystal(RuleContext& ctx, Entity& actor, const Entity& gem, contracts::PlayerKey attacker) {
    auto& d = actor.dragon();
    if (d.healing == gem.uuid && gem.uuid != entity::Uuid{}) {
        d.healing = {};
        damage_dragon(ctx, actor.id, 10.f, true, DragonImpact::crystal, attacker, gem.id);
    }
    if (d.phase != DragonPhase::circle) return;
    if (attacker == contracts::PlayerKey{}) {
        if (const auto candidate = nearest_player(ctx.presences(), gem.position, 64)) attacker = candidate->player;
    }
    const auto* inventory = attacker == contracts::PlayerKey{} ? nullptr : ctx.peek_player(attacker);
    if (inventory && inventory->avatar && (inventory->avatar->game_mode == 0 || inventory->avatar->game_mode == 2)) {
        d.target = attacker;
        dragon_phase(ctx, actor, DragonPhase::strafe);
    }
}
} // namespace circuit::gameplay::detail
