// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "pale_heart.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <map>

namespace circuit::gameplay::operation {
using namespace contracts;

OperationFault corner(RuleContext& ctx, BlockPos pos) {
    if (!within_border(pos) || !ctx.chunk_generation(chunk_of(pos))) return OperationFault::unloaded;
    return in_world(ctx.world(), pos) ? OperationFault::none : OperationFault::outside;
}

std::optional<BlockState> exchange(RuleContext& ctx, BlockPos pos, BlockState state, const BlockEntity* contents) {
    const auto before = ctx.block(pos);
    if (ctx.peek_block_entity(pos)) {
        if (heart_block(before)) detail::hearts::remove(ctx, pos, false);
        if (ctx.peek_block_entity(pos)) ctx.remove_block_entity(pos);
    }
    if (before != state) {
        ctx.write_block(pos, state);
        ctx.record(TraceKind::block_changed, pos, before.raw(), state.raw());
    }
    if (contents) {
        ctx.create_block_entity(pos, contents->kind);
        auto& fresh = *ctx.block_entity(pos);
        const auto order = fresh.order;
        fresh = *contents;
        fresh.order = order;
        fresh.viewers.clear();
    } else if (!ctx.peek_block_entity(pos)) detail::create_contents(ctx, pos, state);
    return before == state ? std::nullopt : std::optional{before};
}
namespace {
struct Box {
    BlockPos low, high;
    [[nodiscard]] std::int64_t volume() const {
        return (std::int64_t(high.x) - low.x + 1) * (std::int64_t(high.y) - low.y + 1) * (std::int64_t(high.z) - low.z + 1);
    }
    [[nodiscard]] bool meets(const Box& b) const {
        return low.x <= b.high.x && b.low.x <= high.x && low.y <= b.high.y && b.low.y <= high.y && low.z <= b.high.z && b.low.z <= high.z;
    }
};

bool loaded(RuleContext& ctx, const Box& box) {
    const auto first = chunk_of(box.low), last = chunk_of(box.high);
    for (auto x = first.x; x <= last.x; ++x)
        for (auto z = first.z; z <= last.z; ++z)
            if (!within_border(BlockPos{x * 16, box.low.y, z * 16}) || !ctx.chunk_generation({x, z})) return false;
    return true;
}

struct Cell {
    BlockPos from;
    BlockState state;
    std::optional<BlockEntity> box{};
};
} // namespace

Planned clone(RuleContext& ctx, const CloneAction& op, const PlacementBudget& budget) {
    const Box from{{std::min(op.first.x, op.last.x), std::min(op.first.y, op.last.y), std::min(op.first.z, op.last.z)},
                   {std::max(op.first.x, op.last.x), std::max(op.first.y, op.last.y), std::max(op.first.z, op.last.z)}};
    const Box to{op.to, {op.to.x + (from.high.x - from.low.x), op.to.y + (from.high.y - from.low.y), op.to.z + (from.high.z - from.low.z)}};
    {
        const CommandActorLevel scope(ctx, op.source);
        for (const auto pos : {op.first, op.last})
            if (const auto fault = corner(ctx, pos); fault != OperationFault::none) return refused(fault);
    }
    {
        const CommandActorLevel scope(ctx, op.target);
        if (const auto fault = corner(ctx, op.to); fault != OperationFault::none) return refused(fault);
    }
    if (op.mode == CloneAction::Mode::normal && op.source == op.target && from.meets(to)) return refused(OperationFault::overlap);
    const auto limit = ctx.game_rule("commandModificationBlockLimit");
    const auto volume = from.volume();
    if (volume > limit) return refused(OperationFault::too_big, {double(limit), double(volume)});
    if (std::cmp_greater(volume, budget.cells) || std::cmp_greater(volume, StoredPlacement::max_cells))
        return std::unexpected(PlacementStatus::capacity);
    auto cells = std::make_shared<std::vector<Cell>>();
    std::int32_t count{};
    {
        const CommandActorLevel scope(ctx, op.source);
        if (!loaded(ctx, from)) return refused(OperationFault::unloaded);
        // The filter names registry states, whose lookup is not cheap.
        std::map<std::uint32_t, bool> matches;
        const auto passes = [&](BlockState state) {
            const auto [it, fresh] = matches.try_emplace(state.raw());
            if (fresh) {
                const auto id = registry_equivalent(state);
                it->second = id && op.filter.contains(*id);
            }
            return it->second;
        };
        for (auto z = from.low.z; z <= from.high.z; ++z)
            for (auto y = from.low.y; y <= from.high.y; ++y)
                for (auto x = from.low.x; x <= from.high.x; ++x) {
                    const BlockPos at{x, y, z};
                    const auto state = ctx.block(at);
                    if (op.mask == CloneAction::Mask::masked ? state.is_air()
                                                             : op.mask == CloneAction::Mask::filtered && !passes(state))
                        continue;
                    auto& cell = cells->emplace_back(at, state);
                    if (const auto* box = ctx.peek_block_entity(at)) cell.box = *box;
                }
    }
    {
        const CommandActorLevel scope(ctx, op.target);
        if (!loaded(ctx, to)) return refused(OperationFault::unloaded);
        const auto& shape = ctx.world();
        // A target outside the world height is skipped, not refused.
        count = static_cast<std::int32_t>(std::ranges::count_if(*cells, [&](const Cell& c) {
            return shape.contains_y(to.low.y + (c.from.y - from.low.y));
        }));
        const auto boxes = std::ranges::any_of(*cells, [](const Cell& c) { return c.box.has_value(); });
        if (boxes && !ctx.available_block_entity_order()) return std::unexpected(PlacementStatus::unavailable);
    }
    if (!count) {
        auto plan = refused(OperationFault::unchanged);
        plan.work = static_cast<std::size_t>(volume);
        return plan;
    }
    Plan plan{true, count, {}, static_cast<std::size_t>(volume)};
    plan.apply = [&ctx, cells, op, from, to] {
        struct Update {
            BlockPos pos;
            BlockState before;
        };
        const auto notify = [&](const std::vector<Update>& updates, bool removed) {
            for (const auto& [pos, before] : updates) {
                // A strict copy still arrives: sand falls and water flows.
                detail::on_placed(ctx, pos, ctx.block(pos), before);
                if (op.strict) continue;
                detail::notify_neighbors(ctx, pos, std::nullopt, before);
                if (removed) detail::shape_updates(ctx, pos, before, ctx.block(pos));
            }
        };
        std::vector<Update> cleared, placed;
        if (op.mode == CloneAction::Mode::move) {
            const CommandActorLevel scope(ctx, op.source);
            for (const auto& cell : *cells)
                if (const auto before = exchange(ctx, cell.from, blocks::air(), nullptr)) cleared.push_back({cell.from, *before});
        }
        {
            const CommandActorLevel scope(ctx, op.target);
            for (const auto& cell : *cells) {
                const BlockPos pos{to.low.x + (cell.from.x - from.low.x), to.low.y + (cell.from.y - from.low.y),
                                   to.low.z + (cell.from.z - from.low.z)};
                if (!ctx.world().contains_y(pos.y)) continue;
                if (const auto before = exchange(ctx, pos, cell.state, cell.box ? &*cell.box : nullptr)) {
                    placed.push_back({pos, *before});
                    // Update the shapes present at the time of the write.
                    // A chest copied below a torch must not dislodge the
                    // torch that will be copied onto it later.
                    if (!op.strict) detail::shape_updates(ctx, pos, *before, cell.state);
                }
            }
            notify(placed, false);
        }
        if (!cleared.empty()) {
            const CommandActorLevel scope(ctx, op.source);
            std::erase_if(cleared, [&](const Update& u) { return !ctx.block(u.pos).is_air(); });
            notify(cleared, true);
        }
    };
    return plan;
}
} // namespace circuit::gameplay::operation
