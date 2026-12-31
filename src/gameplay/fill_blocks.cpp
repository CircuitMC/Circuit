// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "placement_cell.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <map>

namespace circuit::gameplay::operation {
using namespace contracts;

Planned fill_blocks(RuleContext& ctx, const FillBlocks& op, const PlacementBudget& budget) {
    using enum FillBlocks::Mode;
    const BlockPos low{std::min(op.first.x, op.last.x), std::min(op.first.y, op.last.y), std::min(op.first.z, op.last.z)};
    const BlockPos high{std::max(op.first.x, op.last.x), std::max(op.first.y, op.last.y), std::max(op.first.z, op.last.z)};
    const auto state = BlockState::decode(op.state);
    if (!state) return std::unexpected(PlacementStatus::unavailable);
    for (const auto pos : {op.first, op.last})
        if (const auto fault = corner(ctx, pos); fault != OperationFault::none) return refused(fault);
    const auto volume = (std::int64_t(high.x) - low.x + 1) * (std::int64_t(high.y) - low.y + 1) * (std::int64_t(high.z) - low.z + 1);
    const auto limit = ctx.game_rule("commandModificationBlockLimit");
    if (!op.single && volume > limit) return refused(OperationFault::too_big, {double(limit), double(volume)});
    if (std::cmp_greater(volume, budget.cells) || std::cmp_greater(volume, StoredPlacement::max_cells))
        return std::unexpected(PlacementStatus::capacity);
    const auto first = chunk_of(low), last = chunk_of(high);
    for (auto x = first.x; x <= last.x; ++x)
        for (auto z = first.z; z <= last.z; ++z)
            if (!ctx.chunk_generation({x, z})) return refused(OperationFault::unloaded);

    struct Cell {
        BlockPos pos;
        BlockState next;
        bool destroy{};
    };
    auto cells = std::make_shared<std::vector<Cell>>();
    std::map<std::uint32_t, bool> matches;
    const auto passes = [&](BlockState before) {
        if (!op.filtered) return true;
        const auto [it, fresh] = matches.try_emplace(before.raw());
        if (fresh) {
            const auto id = registry_equivalent(before);
            it->second = id && op.filter.contains(*id);
        }
        return it->second;
    };
    // 1.21.4 counts only what differs from the block written. 1.21.8 also
    // counts what was broken.
    const bool broken = ctx.bundle().protocol == 772;
    std::int32_t count{};
    bool refuses{};
    for (auto y = low.y; y <= high.y; ++y)
        for (auto z = low.z; z <= high.z; ++z)
            for (auto x = low.x; x <= high.x; ++x) {
                const BlockPos pos{x, y, z};
                const auto before = ctx.block(pos);
                if (!passes(before) || (op.mode == keep && !before.is_air())) continue;
                const bool shell = x == low.x || x == high.x || y == low.y || y == high.y || z == low.z || z == high.z;
                if (op.mode == outline && !shell) continue;
                const auto next = op.mode == hollow && !shell ? blocks::air() : *state;
                const bool destroy = op.mode == FillBlocks::Mode::destroy && !before.is_air();
                const bool changes = destroy ? broken || !next.is_air() : before != next;
                // An equal block can still lose its contents.
                const auto* box = ctx.peek_block_entity(pos);
                if (!changes && !destroy && !box) continue;
                // A block entity can refuse the new state, for example a
                // jukebox whose disc the state would hide.
                refuses |= op.strict && !ctx.available_block_entity_order();
                // A strict placement keeps the contents as they are. The
                // official server then shows a state that contradicts them,
                // which a saved world here cannot hold.
                refuses |= op.strict && !destroy && box && (box->bound_inventory() || box->loot) &&
                           same_block(before, next) && !box->bound_to(next);
                refuses |= !destroy && !op.strict && !detail::placement_cell(ctx, SetBlock{pos, next.raw(), {}, true}, true);
                cells->push_back({pos, next, destroy});
                // In 1.21.4 taking the disc out already empties the state of
                // a jukebox, so writing it does not count.
                count += changes && (broken || destroy || !box || !jukebox_record(before) || !jukebox_record(next));
            }
    if (refuses) return std::unexpected(PlacementStatus::unavailable);
    // A single destruction succeeds even where nothing stood.
    const bool success = count || (op.single && op.mode == destroy);
    if (cells->empty() && !success) {
        auto plan = refused(OperationFault::unchanged);
        plan.work = static_cast<std::size_t>(volume);
        return plan;
    }
    Plan plan{success, op.single ? 1 : count, {}, static_cast<std::size_t>(volume)};
    if (!success) plan.reply.fault = static_cast<std::uint8_t>(OperationFault::unchanged);
    plan.always = true;
    plan.apply = [&ctx, cells, strict = op.strict] {
        for (const auto& cell : *cells) {
            if (cell.destroy) detail::destroy_by_command(ctx, cell.pos);
            if (strict) {
                const auto* box = ctx.peek_block_entity(cell.pos);
                const auto contents = box && same_block(ctx.block(cell.pos), cell.next) ? std::optional{*box} : std::nullopt;
                if (const auto before = exchange(ctx, cell.pos, cell.next, contents ? &*contents : nullptr))
                    detail::on_placed(ctx, cell.pos, ctx.block(cell.pos), *before);
            } else {
                // Updates of earlier cells can still make a cell refuse. It
                // stays as it is.
                (void)detail::placement_cell(ctx, SetBlock{cell.pos, cell.next.raw(), {}, true}, false);
            }
        }
    };
    return plan;
}
} // namespace circuit::gameplay::operation
