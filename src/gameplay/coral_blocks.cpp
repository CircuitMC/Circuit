// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include <algorithm>

// Living coral blocks and corals (the plants; fans are in coral.cpp) without
// water (coral_dying, pickle_spread; both official servers):
// - without water in a neighbor cell, and for a coral not waterlogged itself,
//   each shape update draws a death 60 + nextInt(40) ticks later, also when
//   one is already scheduled, which then stays; a coral draws it when it is
//   put down or its state changes too, a coral block does not;
// - the tick turns it into the dead one of its kind unless water came back;
// - a coral breaks when the block below it has no sturdy top, leaving its
//   water.
namespace circuit::gameplay::detail::growth {
namespace {
bool plant(std::string_view n) { return n.ends_with("_coral"); }

bool wet(RuleContext& ctx, BlockPos pos, BlockState s) {
    return waterlogged(s) || std::ranges::any_of(contracts::all_directions, [&](Direction d) { return holds_water_fluid(at(ctx, pos.relative(d))); });
}

void draw_death(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (wet(ctx, pos, s)) return;
    schedule(ctx, TickList::block, pos, BlockType::other, static_cast<std::uint32_t>(60 + ctx.random_int(40)), 0);
}
} // namespace

bool living_coral(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto n = name_of(s);
    return !n.starts_with("dead_") && (plant(n) || n.ends_with("_coral_block"));
}

bool dead_coral_plant(BlockState s) {
    const auto n = name_of(s);
    return s.is(BlockType::other) && n.starts_with("dead_") && plant(n);
}

void living_coral_placed(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (plant(name_of(s))) draw_death(ctx, pos, s);
}

void living_coral_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d) {
    if (d == Direction::down && plant(name_of(s)) && !face_sturdy(ctx, at(ctx, pos.relative(d)), Direction::up)) destroy_block(ctx, pos);
    else draw_death(ctx, pos, s);
}

void living_coral_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (wet(ctx, pos, s)) return;
    auto dead = named(ctx, "dead_" + std::string(name_of(s)));
    if (plant(name_of(s))) dead = with(dead, "waterlogged", "false");
    set_block_quiet(ctx, pos, dead);
}

} // namespace circuit::gameplay::detail::growth
