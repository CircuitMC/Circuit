// SPDX-License-Identifier: AGPL-3.0-only
#include "fangs.hpp"
#include "raiders.hpp"
#include "cow_breeding.hpp"
#include "internal.hpp"
#include "team_rules.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::detail::fangs {
using namespace contracts;
namespace {
void bite(RuleContext& ctx, Entity source) {
    auto& owner = source.fangs().owner;
    const auto* caster = owner != entity::Uuid{} ? ctx.find_leash_holder(owner) : nullptr;
    if (caster && !animal::accepts_arrow(*caster)) caster = nullptr;
    const auto id = caster ? caster->id : EntityId{};
    const bool illager = caster && raider(caster->kind);
    PlayerKey player{};
    if (!caster && owner != entity::Uuid{}) {
        const PlayerKey key{owner.high, owner.low};
        if (ctx.presence_of(key)) player = key;
        else owner = {};
    }
    // Check the original box once, including its vertical faces.
    // An unresolved owner gives ordinary magic and no impulse.
    const auto bounds = entity_box(source).inflate(.2, 0., .2);
    for (auto target : entities_intersecting(ctx, bounds)) {
        const auto* other = ctx.peek_entity(target);
        if (!other || other->id == id || !animal::accepts_arrow(*other) ||
            other->kind == EntityKind::armor_stand || !bounds.intersects(entity_box(*other))) continue;
        if (id.value && (team_rules::allied(ctx, owner, other->uuid) ||
            (illager && raider(other->kind) && !team_rules::side(ctx, owner) &&
             !team_rules::side(ctx, other->uuid)))) continue;
        if (player != PlayerKey{} && team_rules::allied(ctx, player, other->uuid)) continue;
        raiders::hit(ctx, source, *other, 6.f, player);
    }
    for (const auto& p : ctx.presences()) {
        if (p.spectator || player == p.player ||
            !bounds.intersects(gameplay::player::body(p.position, ctx.player_pose(p.player)))) continue;
        if ((id.value && team_rules::allied(ctx, owner, p.player)) ||
            (player != PlayerKey{} && team_rules::allied(ctx, player, p.player))) continue;
        hurt(ctx, p.player, source, id, player);
    }
}
} // namespace

void turn(RuleContext& ctx, EntityId id, Entity& actor) {
    const auto cell = block_of(actor.position);
    auto& j = actor.fangs();
    if (actor.tick_count != UINT32_MAX) ++actor.tick_count;
    if (j.fire > 0) --j.fire;
    if (j.warmup > INT32_MIN) --j.warmup;
    if (j.warmup >= 0) return;
    if (j.active == 22) {
        ctx.record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(RemovalReason::despawned));
        ctx.remove_entity(id);
        return;
    }
    if (!j.active++) ctx.record(TraceKind::fang_open, cell, id.value);
    if (j.warmup == -8) bite(ctx, actor);
}
} // namespace circuit::gameplay::detail::fangs
