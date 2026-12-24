// SPDX-License-Identifier: AGPL-3.0-only
#include "campfire_use.hpp"
#include "statistics.hpp"
#include "sensor.hpp"
#include "cake.hpp"
#include "internal.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <algorithm>
#include <bit>

namespace circuit::gameplay {

const recipes::Cooking* campfire_recipe(const GameData* data, std::uint16_t item) {
    if (item && data)
        for (const auto& recipe : data->cooking)
            if (recipe.kind == recipes::Cooking::Kind::campfire && recipe.ingredient.test(item))
                return &recipe;
    return nullptr;
}

namespace detail::camp {
namespace {
bool enabled(BlockState block, std::string_view name) {
    for (const auto& [key, value] : registry::properties(block.registry_state()))
        if (key == name) return value == "true";
    return false;
}

BlockState change(BlockState block, std::string_view name, bool on) {
    const auto id = registry::block_of(block.registry_state()).value();
    auto props = registry::properties(block.registry_state());
    for (auto& [key, value] : props) if (key == name) value = on ? "true" : "false";
    return BlockState::registered(registry::state_of(id, props).value());
}
} // namespace

bool hay(BlockState block) {
    if (!block.is(BlockType::other)) return false;
    const auto id = registry::block_of(block.registry_state());
    return id && registry::game_name(*id) == "hay_block";
}

void adjust(RuleContext& ctx, BlockPos pos, BlockState block) {
    const auto below = ctx.block(pos.relative(contracts::Direction::down));
    if (!below.is_unloaded() && hay(below) != enabled(block, "signal_fire"))
        set_block(ctx, pos, change(block, "signal_fire", hay(below)));
}

BlockState douse(RuleContext& ctx, BlockPos pos, BlockState block) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !is_campfire(block) || !enabled(block, "lit"))
        return block;
    ctx.record(TraceKind::campfire_sound, pos);
    return change(block, "lit", false);
}

void ignite(RuleContext& ctx, BlockPos pos, BlockState block) {
    if (ctx.bundle().rules->id == contracts::portal_rules && is_campfire(block) &&
        !enabled(block, "lit") && !enabled(block, "waterlogged"))
        set_block(ctx, pos, change(block, "lit", true));
}

void create(RuleContext& ctx, BlockPos pos) {
    ctx.create_block_entity(pos, BlockType::other);
    auto& be = *ctx.block_entity(pos);
    be.slots.resize(4);
    be.campfire.emplace();
}

std::optional<Plan> interact(RuleContext& ctx, const contracts::PlayerUse& use,
                             const PlayerInventory& inv, BlockState block) {
    using contracts::ErrorCode;
    if (!is_campfire(block) || use.sneaking || use.cooling) return {};
    const auto& held = inv.slots[use.slot];
    const auto* recipe = held.empty() ? nullptr : campfire_recipe(ctx.data(), held.item);
    if (!recipe) return {};
    if (!cake::active(ctx, use, inv)) return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    const auto* be = ctx.peek_block_entity(use.pos);
    if (be && !be->campfire) return {};
    if (!be && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    std::size_t index{};
    if (be) {
        while (index < be->slots.size() && !be->slots[index].empty()) ++index;
        if (index == be->slots.size()) return {};
    }
    return [&ctx, use, block, index, total = recipe->time, initialize = !be] {
        if (initialize) create(ctx, use.pos);
        auto& player = ctx.player(use.player);
        statistics::award(ctx, player, "minecraft:interact_with_campfire");
        auto& stack = player.slots[use.slot];
        auto& current = *ctx.block_entity(use.pos);
        auto& input = current.slots[index];
        input = stack;
        input.count = 1;
        current.campfire->progress[index] = 0;
        current.campfire->total[index] = total;
        ctx.record(TraceKind::inventory_changed, use.pos, index, 0, contracts::pack_stack(input));
        ctx.record(TraceKind::campfire_slot, use.pos, index, contracts::pack_stack(input), block.raw());
        vibration::block(ctx, vibration::Event::block_change, use.pos, use.player);
        if (use.survival) {
            if (!--stack.count) stack = {};
            record_slot(ctx, player, use.slot);
        }
    };
}

void tick(RuleContext& ctx, BlockPos pos, BlockState block) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->campfire) return;
    const bool occupied = std::ranges::any_of(be->slots, [](const auto& slot) { return !slot.empty(); });
    const bool cooling = std::ranges::any_of(be->campfire->progress, [](auto elapsed) { return elapsed > 0; });
    if (!occupied && !cooling) return;
    if (!enabled(block, "lit")) {
        if (!cooling) return;
        auto& times = *ctx.block_entity(pos)->campfire;
        for (std::size_t i = 0; i < times.progress.size(); ++i) {
            auto& elapsed = times.progress[i];
            if (elapsed > 0) elapsed = std::min(std::max(0, elapsed - 2), times.total[i]);
        }
        return;
    }
    if (!occupied) return;
    auto& current = *ctx.block_entity(pos);
    for (std::size_t i = 0; i < current.slots.size(); ++i) {
        auto& input = current.slots[i];
        if (input.empty()) continue;
        auto& elapsed = current.campfire->progress[i];
        // Imported clocks are signed NBT ints and wrap at INT_MAX.
        const auto next = std::bit_cast<std::int32_t>(std::bit_cast<std::uint32_t>(elapsed) + 1U);
        if (next < current.campfire->total[i]) {
            elapsed = next;
            continue;
        }
        const auto* recipe = campfire_recipe(ctx.data(), input.item);
        const auto& result = recipe ? recipe->result : input;
        if (!ctx.final_ids() || !ctx.can_spawn_linked((result.count + 9U) / 10U)) continue;
        drop_contents(ctx, pos, {result});
        elapsed = next;
        ctx.record(TraceKind::inventory_changed, pos, i, contracts::pack_stack(input), 0);
        ctx.record(TraceKind::campfire_slot, pos, i, contracts::pack_stack(result), block.raw());
        vibration::block(ctx, vibration::Event::block_change, pos);
        input = {};
    }
}

} // namespace detail::camp
} // namespace circuit::gameplay
