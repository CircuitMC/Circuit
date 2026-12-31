// SPDX-License-Identifier: AGPL-3.0-only
#include "pottery.hpp"
#include "explorer_chart.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include "sensor.hpp"
#include "cake.hpp"
#include "internal.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::pottery {
using contracts::ErrorCode;

void create(RuleContext& ctx, BlockPos pos) {
    ctx.create_block_entity(pos, BlockType::other);
    auto& be = *ctx.block_entity(pos);
    be.slots.resize(1);
    be.pot_sherds = brick_sides;
}

// Retain the displayed stack and the four sides independently of the
// residual components. Never silently consume a second occupied slot.
std::optional<BlockEntity> prepare(RuleContext& ctx, const ItemStack& held) {
    BlockEntity be{};
    be.kind = BlockType::other;
    be.pot_sherds = brick_sides;
    be.slots.resize(1);
    if (held.components.empty()) return be;
    const auto* data = ctx.data();
    if (!data || !data->container_of || !data->with_container || !data->place_pot ||
        held.components.protocol() != ctx.bundle().protocol || has_block_payload(held.components)) return {};
    auto slots = data->container_of(held.components);
    if (!slots || (slots->size() > 1 &&
        !std::ranges::all_of(std::span(*slots).subspan(1), &ItemStack::empty))) return {};
    if (!slots->empty()) be.slots.front() = std::move(slots->front());
    auto patch = data->with_container(held.components, {});
    if (!patch) return {};
    auto rest = data->place_pot(*patch, *be.pot_sherds);
    if (!rest) return {};
    be.components = std::move(*rest);
    if (!be.valid_pot()) return {};
    return be;
}

void install(RuleContext& ctx, BlockPos pos, const BlockEntity& after) {
    auto* be = ctx.block_entity(pos);
    if (!be || !be->pot_sherds) return;
    be->pot_sherds = after.pot_sherds;
    be->components = after.components;
    be->slots = after.slots;
    if (!be->slots.front().empty()) container_changed(ctx, pos);
}

namespace {
// A table can depend on the pot's location or turn a blank map into a
// treasure chart. Plan against the same stack that will occupy the slot.
ItemStack preview(RuleContext& ctx, BlockPos pos, const BlockEntity* be, LootCharts& charts) {
    if (!be) return {};
    if (!be->loot) return be->slots.front();
    RewardContext env;
    charts.bind(env, ctx, pos);
    return bonus_contents(ctx.data(), be->loot, 1, &env).front();
}
} // namespace

unsigned content_count(RuleContext& ctx, BlockPos pos, const BlockEntity* be) {
    LootCharts charts;
    return preview(ctx, pos, be, charts).count;
}

std::optional<Plan> interact(RuleContext& ctx, const contracts::PlayerUse& use,
                             const PlayerInventory& inv, BlockState state) {
    if (!is_decorated_pot(state)) return {};
    if (!cake::active(ctx, use, inv)) return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    if (use.sneaking && (!inv.slots[contracts::hotbar_first + inv.avatar->held].empty() ||
                         !inv.slots[contracts::offhand_slot].empty())) return {};
    const auto* be = ctx.peek_block_entity(use.pos);
    if (be && !be->pot_sherds) return std::unexpected(ErrorCode::unsupported);
    const auto& stack = inv.slots[use.slot];
    LootCharts charts;
    const auto existing = preview(ctx, use.pos, be, charts);
    const auto limit = items::max_stack(stack);
    const bool insert = !use.cooling && !stack.empty() && existing.count < limit &&
                        (existing.empty() || existing.same_kind(stack));
    if (!insert && use.slot == contracts::offhand_slot) return {};
    if (insert && !be && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    return [&ctx, use, limit, insert, initialize = !be, sealed = be && be->loot, existing, charts = std::move(charts)] {
        if (sealed) {
            charts.publish(ctx);
            auto* box = ctx.block_entity(use.pos);
            box->slots.front() = existing;
            box->loot = {};
        }
        if (insert) {
            if (initialize) create(ctx, use.pos);
            auto& player = ctx.player(use.player);
            auto& held = player.slots[use.slot];
            auto& slot = ctx.block_entity(use.pos)->slots.front();
            const auto before = contracts::pack_stack(slot);
            if (slot.empty()) { slot = held; slot.count = 1; }
            else ++slot.count;
            ctx.record(TraceKind::inventory_changed, use.pos, 0, before, contracts::pack_stack(slot));
            ctx.record(TraceKind::decorated_pot_use, use.pos, 1, slot.count, limit);
            if (use.survival) {
                if (!--held.count) held = {};
                record_slot(ctx, player, use.slot);
            }
            container_changed(ctx, use.pos);
        } else ctx.record(TraceKind::decorated_pot_use, use.pos, 2);
        vibration::block(ctx, vibration::Event::block_change, use.pos, use.player);
        // Keep successes and failures separate when repeated clicks share a tick.
        queue_block_event(ctx, {use.pos, BlockType::other, 2, static_cast<std::uint8_t>(!insert)});
    };
}

namespace {
BlockState crack(BlockState state) {
    auto props = registry::properties(state.registry_state());
    for (auto& [key, value] : props) if (key == "cracked") value = "true";
    const auto block = registry::block_of(state.registry_state()).value();
    return BlockState::registered(registry::state_of(block, props).value());
}
} // namespace

BlockState struck(RuleContext& ctx, BlockState state, const ItemStack& tool) {
    const auto* data = ctx.data();
    if (!data || !std::ranges::binary_search(data->pot_breakers, tool.item)) return state;
    if (!data->keeps_pot.empty() && (!data->enchantment_level ||
        std::ranges::any_of(data->keeps_pot, [&](auto id) { return data->enchantment_level(tool, id) > 0; })))
        return state;
    return crack(state);
}

std::vector<ItemStack> drops(RuleContext& ctx, BlockPos pos, BlockState state) {
    if (!ctx.game_rule("doTileDrops")) return {};
    const auto* be = ctx.peek_block_entity(pos);
    if (be && !be->pot_sherds) return {};
    const auto& sides = be ? *be->pot_sherds : brick_sides;
    if (state == crack(state)) {
        std::vector<ItemStack> out;
        for (const auto item : sides) out.push_back({item, 1});
        return out;
    }
    ItemStack pot{items::decorated_pot, 1};
    if (sides != brick_sides) {
        const auto* data = ctx.data();
        if (!data || !data->pot_decorations) return {};
        const auto patch = data->pot_decorations(sides);
        if (!patch) return {};
        pot.components = *patch;
    }
    return {std::move(pot)};
}

bool fragile(RuleContext& ctx, BlockState block) {
    return ctx.bundle().rules->id == contracts::portal_rules && is_decorated_pot(block) &&
           ctx.game_rule("projectilesCanBreakBlocks");
}

bool shatter(RuleContext& ctx, BlockPos pos, bool trident) {
    const auto block = ctx.block(pos);
    if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.game_rule("projectilesCanBreakBlocks")) return false;
    // Only an unmodeled state carries a registry number.
    if (const auto id = block.is(BlockType::other) ? registry::block_of(block.registry_state()) : std::nullopt;
        id && !is_decorated_pot(block)) {
        const auto name = registry::game_name(*id);
        if (name != "chorus_flower" && !(trident && name == "pointed_dripstone")) return false;
        if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return false;
        ctx.record(TraceKind::level_event, pos, 2001, block.raw());
        drop_items(ctx, pos, block, {}, true);
        set_block(ctx, pos, waterlogged(block) ? blocks::water_source() : blocks::air());
        return true;
    }
    if (!is_decorated_pot(block)) return false;
    const auto* be = ctx.peek_block_entity(pos);
    if (be && !be->pot_sherds) return false;
    const auto count = content_count(ctx, pos, be);
    if (!ctx.final_ids() || !ctx.can_spawn_linked(4 + (count + 9) / 10)) return false;
    const auto broken = crack(block);
    if (broken != block) set_block_quiet(ctx, pos, broken);
    ctx.record(TraceKind::level_event, pos, 2001, broken.raw());
    destroy_block(ctx, pos, false);
    return true;
}

} // namespace circuit::gameplay::detail::pottery
