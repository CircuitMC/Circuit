// SPDX-License-Identifier: AGPL-3.0-only
#include "archaeology.hpp"
#include "cake.hpp"
#include "internal.hpp"
#include "criteria.hpp"
#include "item_wear.hpp"
#include "trial_rules.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::archaeology {
using contracts::Brushable;
using contracts::ErrorCode;
using contracts::Excavation;

Plan place(RuleContext& ctx, const contracts::SetBlock& c, BlockState state, bool* changed) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !brushable(state) || c.spawner || c.program ||
        c.trial || (c.treasure && (!c.command_placement || c.treasure->strokes)))
        return std::unexpected(ErrorCode::invalid_block_state);
    const auto old = ctx.block(c.pos);
    const auto* previous = same_block(old, state) ? ctx.peek_block_entity(c.pos) : nullptr;
    if (previous && !previous->treasure) return std::unexpected(ErrorCode::unsupported);
    if (!previous && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    // The older release refuses a change of the contents alone, like that of a spawner.
    if (previous && old == state && c.treasure && ctx.bundle().protocol == 769)
        return std::unexpected(ErrorCode::not_usable);
    if (previous && old == state && (!c.treasure || previous->treasure == c.treasure)) return [] {};
    if (c.treasure) {
        BlockEntity test{};
        test.kind = BlockType::other;
        test.treasure = c.treasure;
        if (!test.valid_treasure() || !test.bound_protocol(ctx.bundle().protocol))
            return std::unexpected(ErrorCode::invalid_block_state);
    }
    return [&ctx, pos = c.pos, state, content = c.treasure, changed] {
        const bool placed = set_block(ctx, pos, state);
        if (ctx.block(pos) != state) return;
        if (!ctx.peek_block_entity(pos)) {
            ctx.create_block_entity(pos, BlockType::other);
            ctx.block_entity(pos)->treasure = Brushable{Excavation{}};
        }
        if (content) ctx.block_entity(pos)->treasure = content;
        if (!placed) ctx.record(TraceKind::brush_update, pos, state.raw());
        if (changed) *changed = true;
    };
}

namespace {
void release(RuleContext& ctx, const contracts::PlayerUse& use, Excavation e, BlockState state, BlockState ordinary) {
    if (!e.item.empty()) {
        // The item emerges through the first face touched, even if
        // another player completes the excavation from a different side.
        const auto p = use.pos.relative(*e.face);
        Entity drop;
        drop.position = {p.x + .5, p.y + .625, p.z + .5};
        drop.last_tick = ctx.now();
        drop.item().stack = std::move(e.item);
        auto& count = drop.item().stack.count;
        count = static_cast<std::uint8_t>(std::min<int>(count, 10 + ctx.random_int(21)));
        const auto id = ctx.spawn_entity(drop);
        record_spawn(ctx, id, drop);
    }
    ctx.record(TraceKind::brush_complete, use.pos, state.raw());
    set_block(ctx, use.pos, ordinary);
    if (use.survival) {
        auto& inv = ctx.player(use.player);
        auto& tool = inv.slots[use.slot];
        if (use.wear_stream && spares_durability(tool, ctx.data(), *use.wear_stream)) return;
        criteria::wear_slot(ctx, inv, use.slot);
    }
}
} // namespace

Plan stroke(RuleContext& ctx, const contracts::PlayerUse& use, const PlayerInventory& inv, BlockState state) {
    if (!cake::active(ctx, use, inv) || use.cooling || use.spared || use.face > Direction::east ||
        inv.slots[use.slot].item != items::brush || state.is_air()) return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    const auto sound = [&ctx, use, state] {
        ctx.record(TraceKind::brush_stroke, use.pos,
                   state.raw() | (static_cast<std::uint64_t>(use.face) << 32), use.player.hi, use.player.lo);
    };
    if (!brushable(state)) return sound;
    const auto* be = ctx.peek_block_entity(use.pos);
    if (be && !be->treasure) return std::unexpected(ErrorCode::unsupported);
    if (!be && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    if (ctx.now() > UINT64_MAX - 40) return std::unexpected(ErrorCode::counter_overflow);
    Excavation e = be ? *be->treasure : Excavation{};
    e.decay = ctx.now() + 40;
    // Continued strokes can prevent decay while the block is cooling.
    if (e.ready > ctx.now()) return [&ctx, sound, pos = use.pos, record = Brushable{std::move(e)}] {
        sound();
        ctx.block_entity(pos)->treasure = record;
    };
    std::optional<trial_rules::Selection> reward;
    std::string found;
    if (!e.table.empty()) {
        reward = trial_rules::draw(ctx, use.pos, e.table, &*inv.avatar, e.seed);
        if (!reward) return std::unexpected(ErrorCode::unsupported);
        if (!reward->items.empty()) e.item = reward->items.front();
        e.seed = 0;
        found = std::exchange(e.table, {});
    }
    if (!e.face) e.face = use.face;
    e.ready = ctx.now() + 10;
    if (++e.strokes == 10) {
        if (!e.item.empty() && !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::counter_overflow);
        const auto id = registry::block_of(state.registry_state());
        const auto name = registry::game_name(*id) == "suspicious_sand" ? "sand" : "gravel";
        const auto replace = registry::find_block(ctx.bundle().schema.content_release, name);
        if (!replace) return std::unexpected(ErrorCode::unsupported);
        const auto ordinary = BlockState::registered(registry::block(*replace).default_state);
        return [&ctx, sound, use, e = std::move(e), state, ordinary] {
            sound();
            release(ctx, use, e, state, ordinary);
        };
    }
    const auto next = dusted(state, e.dust());
    return [&ctx, sound, pos = use.pos, record = Brushable{std::move(e)}, initialize = !be,
            reward = std::move(reward), found = std::move(found), player = use.player, state, next] {
        sound();
        if (reward) {
            reward->commit(ctx);
            ctx.credit(player, {.trigger = "minecraft:player_generates_container_loot", .at = pos, .id = found});
        }
        if (initialize) ctx.create_block_entity(pos, BlockType::other);
        ctx.block_entity(pos)->treasure = record;
        schedule_fall(ctx, pos);
        if (next != state) set_block(ctx, pos, next);
        else if (record->strokes == 1) ctx.record(TraceKind::brush_update, pos, next.raw());
    };
}

} // namespace circuit::gameplay::detail::archaeology
