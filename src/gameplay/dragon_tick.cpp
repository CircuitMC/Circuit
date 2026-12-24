// SPDX-License-Identifier: AGPL-3.0-only
#include "dragon_motion.hpp"
#include "dragon_strategy.hpp"
#include "end_arena.hpp"
#include "internal.hpp"
#include <bit>
#include <cmath>

namespace circuit::gameplay::detail {
namespace {
using contracts::TraceKind;

void heal_from_crystal(RuleContext& ctx, Entity& actor) {
    auto& d = actor.dragon();
    if (d.phase == DragonPhase::dying) return;
    const auto p = contracts::block_of(actor.position);
    auto random = own_random(actor);
    const bool acquire = random.next_int(10) == 0;
    keep_random(actor, random);
    if (!acquire && (d.healing == entity::Uuid{} || actor.tick_count % 10)) return;
    double best = 0;
    entity::Uuid next{};
    for (const auto id : ctx.entities_in_cells({p.x-41,p.y-34,p.z-41}, {p.x+41,p.y+40,p.z+41})) {
        const auto* e = ctx.peek_entity(id);
        if (!e || e->kind != EntityKind::end_crystal || e->uuid == entity::Uuid{}) continue;
        if (e->uuid == d.healing && actor.tick_count % 10 == 0 && d.health < 200.f) {
            d.health = std::min(200.f, d.health + 1.f);
            ctx.record(TraceKind::dragon_heal, p, actor.id.value, id.value, std::bit_cast<std::uint32_t>(d.health));
        }
        if (!acquire) continue;
        const double dx = actor.position.x - e->position.x, dy = actor.position.y - e->position.y,
                     dz = actor.position.z - e->position.z;
        const auto distance = dx*dx + dy*dy + dz*dz;
        if (next == entity::Uuid{} || distance < best) {
            next = e->uuid;
            best = distance;
        }
    }
    if (acquire) d.healing = next;
}

void death(RuleContext& ctx, Entity& actor) {
    auto& d = actor.dragon();
    const auto id = actor.id;
    const auto cell = contracts::block_of(actor.position);
    const auto elapsed = unsigned(d.death_ticks) + 1;
    const auto* fight = ctx.end_fight();
    const bool tracked = fight && fight->dragon == actor.uuid && !fight->killed;
    const int total = !ctx.game_rule("doMobLoot") ? 0 : tracked && !fight->previously_killed ? 12000 : 500;
    if (elapsed == 1 && !d.silent)
        ctx.record(TraceKind::level_event, cell, 1028, 0, ctx.game_rule("globalSoundEvents") != 0);
    if (elapsed >= 180) ctx.record(TraceKind::dragon_death, cell, id.value, elapsed, d.silent);
    // There are ten instalments at 155,160,...,200. The last one and
    // the remaining fifth are separate awards and can merge differently.
    // An award may allocate one or more entities. Retain position and
    // identity across it, never a reference into the previous actor table.
    const auto at = actor.position;
    const Vec3 next{at.x, at.y + .1, at.z};
    if (total && elapsed > 150 && elapsed % 5 == 0) award_experience(ctx, at, total * 8 / 100);
    if (elapsed == 200) {
        if (total) award_experience(ctx, next, total / 5);
        arena::defeated(ctx, *ctx.peek_entity(id));
        ctx.record(TraceKind::entity_removed, contracts::block_of(next), id.value,
                   static_cast<std::uint64_t>(RemovalReason::hurt));
        ctx.remove_entity(id);
        return;
    }
    ctx.entity(id)->dragon().death_ticks = static_cast<std::uint16_t>(elapsed);
    ctx.relocate_entity(id, next);
}
} // namespace

void run_ender_dragon(RuleContext& ctx, EntityId id, Entity& actor) {
    ++actor.tick_count;
    auto& d = actor.dragon();
    if (d.hurt_time) --d.hurt_time;
    if (d.player_memory && !--d.player_memory) d.last_player = {};
    if (d.last_mob != entity::Uuid{} && ++d.mob_elapsed > 100) {
        d.last_mob = {};
        d.mob_elapsed = 0;
    }
    if (d.invulnerable_time) --d.invulnerable_time;
    if (auto* fight = ctx.end_fight(); fight && fight->dragon == actor.uuid) fight->absent_ticks = 0;
    if (d.health <= 0) return death(ctx, actor);
    if (d.no_ai) return;
    heal_from_crystal(ctx, actor);
    d.remember(actor.position.y);
    dragon_strategy(ctx, actor);
    auto* current = ctx.entity(id);
    if (!current || current->dragon().health <= 0) return;
    move_dragon(ctx, *current);
    if (auto* moved = ctx.entity(id)) dragon_contact(ctx, *moved);
}

} // namespace circuit::gameplay::detail
