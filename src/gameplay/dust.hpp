// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <algorithm>

namespace circuit::gameplay::detail::dust {
// The ordinary (non-experimental) update order of a wire and its neighbours.
std::array<BlockPos, 7> power_order(BlockPos pos);

inline bool enabled(const RuleContext& ctx) {
    return ctx.data() && ctx.data()->redstone_experiments;
}

// Travel is the direction in which a wave enters the current cell. Turning
// a corner turns the local frame along with it.
inline std::array<Direction, 6> order(Direction travel) {
    return {contracts::opposite(travel), travel, contracts::counter_clockwise(travel),
            contracts::clockwise(travel), Direction::down, Direction::up};
}

inline Direction heading(RuleContext& ctx, std::optional<Direction> entry) {
    if (entry && contracts::is_horizontal(*entry)) return *entry;
    return spread_order[ctx.random_int(4)];
}

// Inbound edges match the ordinary dust strength rule. Outbound edges
// reverse that lookup. A transparent support can make a step one-way.
template<class Read>
std::uint8_t strength(RuleContext& ctx, BlockPos pos, Read&& read) {
    int level = best_neighbor_signal(ctx, pos, false);
    if (level == 15) return 15;
    const bool clear = !is_conductor(ctx.block(pos.relative(Direction::up)));
    for (const auto d : spread_order) {
        const auto n = pos.relative(d);
        const auto side = ctx.block(n);
        if (side.is(BlockType::redstone_wire)) level = std::max(level, read(n, side) - 1);
        const bool solid = is_conductor(side);
        if (solid && !clear) continue;
        const auto step = n.relative(solid ? Direction::up : Direction::down);
        const auto s = ctx.block(step);
        if (s.is(BlockType::redstone_wire)) level = std::max(level, read(step, s) - 1);
    }
    return static_cast<std::uint8_t>(level);
}

template<class Visit>
void downstream(RuleContext& ctx, BlockPos pos, Direction travel, Visit&& visit) {
    const auto directions = order(travel);
    auto pass = [&](Direction vertical, bool step) {
        for (int i = 0; i < 4; ++i) {
            const auto d = directions[i];
            auto n = pos.relative(d);
            if (step) {
                if (vertical == Direction::down && is_conductor(ctx.block(n))) continue;
                n = n.relative(vertical);
            }
            const auto s = ctx.block(n);
            if (s.is(BlockType::redstone_wire)) visit(n, s, d);
        }
    };
    pass(Direction::down, false);
    if (is_conductor(ctx.block(pos.relative(Direction::down)))) pass(Direction::down, true);
    if (!is_conductor(ctx.block(pos.relative(Direction::up)))) pass(Direction::up, true);
}

// Starting a change at an existing wire and breaking a wire require
// different seeds. A removed cell never participates in the final graph.
void propagate(RuleContext&, BlockPos, BlockState, std::uint8_t power, std::optional<Direction> entry);
void disconnect(RuleContext&, BlockPos, BlockState previous);
} // namespace circuit::gameplay::detail::dust
