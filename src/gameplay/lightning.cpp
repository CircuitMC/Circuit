// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "body_candidates.hpp"
#include "criteria.hpp"
#include "sensor.hpp"
#include "player_internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail {
namespace {
using contracts::TraceKind;

// Whether it lit a fire.
bool ignite(RuleContext& ctx, BlockPos where) {
    if (!contracts::within_border(where) || !ctx.world().contains_y(where.y)) return false;
    const auto before = ctx.block(where);
    ignite_blast_cell(ctx, where);
    return ctx.block(where) != before;
}

void contact_fire(std::int32_t& ticks) {
    if (ticks < 0) ticks = 160;
    else if (ticks < 32767) ++ticks;
}

void discharge(RuleContext& ctx, EntityId id, Vec3 at, contracts::PlayerKey cause) {
    // Overlap is strict at each face. A body can extend into the column
    // even when its feet are below it or outside it horizontally.
    const physics::Aabb area{at.x - 3., at.y - 3., at.z - 3., at.x + 3., at.y + 9., at.z + 3.};
    std::vector<Criterion::Actor> victims;
    // Allow for the full width and height of a ghast before testing
    // exact boxes. A wind charge hangs .15 below its position.
    const auto ids = body_candidates(ctx, contracts::block_of({area.min_x - 2., area.min_y - 4., area.min_z - 2.}),
                                     contracts::block_of({area.max_x + 2., area.max_y + .15, area.max_z + 2.}));
    for (const auto target : ids) {
        if (target == id) continue;
        const auto* body = ctx.peek_entity(target);
        if (!body || !area.intersects(entity_box(*body))) continue;
        // A villager is still one for the trigger, though the strike turns it.
        if (cause != contracts::PlayerKey{}) victims.push_back(criteria::describe(*body));
        if (animal_species(body->kind) || body->kind == EntityKind::endermite || body->undead_family() ||
            body->fish_family() || body->has_ground_body()) {
            strike_creature(ctx, target, id);
        } else if (body->kind == EntityKind::item) {
            if (item_resists(ctx, body->item().stack, "minecraft:lightning_bolt")) continue;
            if (!hurt_item(ctx, target, 5)) contact_fire(ctx.entity(target)->item().fire);
        } else if (body->kind == EntityKind::trident) {
            contact_fire(ctx.entity(target)->trident().fire);
        } else if (body->kind == EntityKind::arrow) {
            contact_fire(ctx.entity(target)->arrow().fire);
        }
    }
    for (const auto& p : ctx.presences()) {
        if (p.spectator || !area.intersects(player::body(p.position, ctx.player_pose(p.player)))) continue;
        const auto* current = ctx.peek_player(p.player);
        if (!current || !current->avatar || current->avatar->living.dead ||
            !survival_like(current->avatar->game_mode)) continue;
        if (cause != contracts::PlayerKey{}) victims.push_back({.type = "minecraft:player", .position = p.position});
        auto& inv = ctx.player(p.player);
        auto& avatar = *inv.avatar;
        if (player::hit(ctx, inv, avatar, Harm::lightning_bolt, 5.f).lethal) {
            player_death(ctx, p.player, avatar);
            ctx.remove_dead_player(p.player);
        }
    }
    ctx.credit(cause, {.trigger = "minecraft:channeled_lightning", .victims = std::move(victims)});
}
} // namespace

bool channeling_sky(RuleContext& ctx, BlockPos cell) {
    if (ctx.dimension() != contracts::DimensionId::overworld || !ctx.sky().thundering ||
        !contracts::within_border(cell)) return false;
    const auto shape = ctx.world();
    for (++cell.y; cell.y < shape.min_y + shape.height; ++cell.y) {
        const auto state = ctx.block(cell);
        if (state.is_air()) continue;
        if (state == BlockState::unloaded_sentinel() || state.is(BlockType::water) || is_lava(state) ||
            waterlogged_block(state) || !physics::collision_boxes(state, ctx.bundle().schema.content_release).empty())
            return false;
    }
    return true;
}

EntityId spawn_lightning(RuleContext& ctx, Vec3 position, bool summoned, bool visual, contracts::PlayerKey cause) {
    Entity bolt{EntityKind::lightning_bolt};
    bolt.position = position;
    bolt.lightning().visual = visual;
    bolt.lightning().cause = cause;
    if (!summoned) bolt.lightning().yaw = ctx.random_float() * 360.f;
    const auto id = ctx.spawn_entity(bolt);
    if (!summoned) {
        // Observers receive a cell-aligned spawn followed by movement to
        // the exact impact. Spatial ownership always uses the real hit.
        const auto pos = contracts::block_of(position);
        bolt.position = {pos.x + .5, static_cast<double>(pos.y), pos.z + .5};
    }
    record_spawn(ctx, id, bolt);
    return id;
}

void run_lightning(RuleContext& ctx, EntityId id, Entity& entity) {
    const auto at = entity.position;
    const auto cell = contracts::block_of(at);
    auto random = own_random(entity);
    auto& bolt = entity.lightning();
    ++entity.tick_count;
    const bool first = bolt.life == 2;
    if (first) bolt.flashes = static_cast<std::uint8_t>(1 + random.next_int(3));
    --bolt.life;
    bool flash = false;
    if (bolt.life < 0) {
        if (!bolt.flashes) {
            criteria::struck(ctx, entity);
            ctx.record(TraceKind::entity_removed, cell, id.value, static_cast<unsigned>(RemovalReason::despawned));
            ctx.remove_entity(id);
            return;
        }
        if (random.next_int(10) < -bolt.life) {
            --bolt.flashes;
            bolt.life = 1;
            flash = true;
        }
    }
    if (first) {
        vibration::offer(ctx, {vibration::Event::lightning_strike, at, entity.uuid});
        auto struck = cell;
        // An exact integral height is the top face of the block below.
        if (at.y - cell.y < 1.e-6) --struck.y;
        strike_copper(ctx, struck, random);
    }
    if (!bolt.visual && (first || flash) && ctx.difficulty() >= 2 && ctx.game_rule("doFireTick")) {
        if (ignite(ctx, cell)) ++bolt.fires;
        if (first) for (int i = 0; i < 4; ++i) {
            const BlockPos beside{cell.x + random.next_int(3) - 1, cell.y + random.next_int(3) - 1,
                                  cell.z + random.next_int(3) - 1};
            if (ignite(ctx, beside)) ++bolt.fires;
        }
    }
    keep_random(entity, random);
    if (!bolt.visual && bolt.life >= 0) discharge(ctx, id, at, bolt.cause);
}
} // namespace circuit::gameplay::detail
