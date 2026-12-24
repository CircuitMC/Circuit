// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "gateway.hpp"
#include "entity_travel.hpp"
#include "body_candidates.hpp"
#include "internal.hpp"
#include <circuit/gameplay/player.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::gates {
namespace {
using contracts::TraceKind;
constexpr std::uint8_t pulse_ticks = 40;

void pulse(RuleContext& ctx, BlockPos source) {
    if (auto* block = ctx.block_entity(source); block && block->gateway) {
        block->gateway->cooldown = pulse_ticks;
        // The block event is delivered on the next active turn. Its
        // internal discriminator is distinct from the spawner's event.
        queue_block_event(ctx, {source, BlockType::other, 4, 0});
    }
}

Vec3 center(BlockPos cell) {
    return {cell.x + .5, double(cell.y), cell.z + .5};
}

bool player_contact(RuleContext& ctx, BlockPos source, const physics::Aabb& area) {
    for (const auto& p : ctx.presences()) {
        if (p.spectator || !area.intersects(player::body(p.position, ctx.player_pose(p.player)))) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar) continue;
        const auto& a = *inv->avatar;
        if (a.living.dead || a.awaiting_credits || a.sleeping_at || a.game_mode == 3 ||
            a.dimension != ctx.dimension() || a.position != p.position) continue;
        if (a.vehicle.value) continue; // Travels with the vehicle only.
        if (a.portal.cooldown) {
            ctx.player(p.player).avatar->portal.cooldown = PlayerPortalState::cooldown_ticks;
            continue;
        }
        const auto to = landing(ctx, source);
        auto& visitor = *ctx.player(p.player).avatar;
        visitor.portal = {};
        visitor.portal.cooldown = PlayerPortalState::cooldown_ticks;
        if (!to) continue;
        visitor.position = center(*to);
        visitor.on_ground = false;
        ctx.relocate_player(p.player, visitor.position);
        ctx.record(TraceKind::gateway_arrival, *to, p.player.hi, p.player.lo);
        pulse(ctx, source);
        return true;
    }
    return false;
}

bool eligible(RuleContext& ctx, const Entity& e) {
    if (e.returns) return false;
    if (e.kind == EntityKind::item) return !e.item().portal.waiting();
    return travel::eligible(e, ctx.bundle().protocol) && !ctx.vehicle_of(e.id).value;
}
} // namespace

void tick(RuleContext& ctx, BlockPos pos) {
    const auto* prior = ctx.peek_block_entity(pos);
    if (!prior || !prior->gateway) return;
    auto& g = *ctx.block_entity(pos)->gateway;
    if (g.age != INT64_MAX) ++g.age;
    if (g.cooldown) {
        --g.cooldown;
        return;
    }
    if (g.age % 2400 == 0) return pulse(ctx, pos);
    const double x = pos.x, y = pos.y, z = pos.z;
    const physics::Aabb area{x, y, z, x+1, y+1, z+1};
    if (player_contact(ctx, pos, area)) return;
    // Broad phase uses feet cells. Resolve only candidates intersecting
    // the portal block, preserving the same ordering across chunk loads.
    const BlockPos low{pos.x - 3, pos.y - 5, pos.z - 3};
    const BlockPos high{pos.x + 3, pos.y + 1, pos.z + 3};
    for (const auto id : body_candidates(ctx, low, high)) {
        const auto* e = ctx.peek_entity(id);
        if (!e || !eligible(ctx, *e) || travel::leaves_at_once(e->kind) || e->gateway_cell || !area.intersects(entity_box(*e))) continue;
        if (e->kind == EntityKind::item && e->item().portal.cooldown) {
            ctx.entity(id)->item().portal.cooldown = 300;
            continue;
        }
        if (e->gateway_wait) {
            ctx.entity(id)->gateway_wait = travel::cooldown(e->kind);
            continue;
        }
        ctx.entity(id)->gateway_cell = pos;
        ctx.entity(id)->contact_kind = PortalContactKind::gateway;
    }
}

void visit(RuleContext& ctx, EntityId id) {
    auto* actor = ctx.entity(id);
    if (!actor->gateway_cell) return;
    const auto source = *actor->gateway_cell;
    actor->gateway_cell.reset();
    actor->contact_kind = {};
    if (!eligible(ctx, *actor)) return;
    const auto start_cooldown = [](Entity& e) {
        if (e.kind == EntityKind::item) e.item().portal = {false, 301}; // the upcoming item turn consumes one
        else e.gateway_wait = travel::cooldown(e.kind);
    };
    const auto destination = landing(ctx, source);
    if (!destination) {
        // A gate replaced since the contact moves nobody, but counts as used.
        if (!gateway::block(ctx.block(source))) start_cooldown(*ctx.entity(id));
        return;
    }
    // Landing may have attached an entire island. The source must not
    // retain pointers to the old tables during that operation.
    actor = ctx.entity(id);
    if (!actor) return;
    start_cooldown(*actor);
    if (actor->kind != EntityKind::item) {
        travel::forget_way(*actor);
        // Recorded for pearls without an owner only.
        if (actor->kind == EntityKind::ender_pearl && actor->ender_pearl().thrown && actor->ender_pearl().thrown->ownerless) {
            actor->velocity = {};
            actor->ender_pearl().thrown->yaw = actor->ender_pearl().thrown->pitch = 0.f;
        }
    }
    const auto from = contracts::chunk_of(contracts::block_of(actor->position));
    const auto to = contracts::chunk_of(*destination);
    if (from != to) ctx.record(TraceKind::entity_changed_chunk, *destination, id.value,
                               contracts::pack_chunk(from), contracts::pack_chunk(to));
    ctx.relocate_entity(id, center(*destination));
    for (const auto rider : travel::riders(*ctx.peek_entity(id))) boats::follow(ctx, rider);
    travel::follow_seats(ctx, *ctx.peek_entity(id));
    pulse(ctx, source);
}
} // namespace circuit::gameplay::detail::gates
