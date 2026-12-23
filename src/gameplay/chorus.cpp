// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include <algorithm>
#include <array>

// Chorus flowers and plants (chorus_growth and chorus_growth_many, recorded on
// the official 1.21.8 server and matched draw for draw; minecraft.wiki "Chorus
// Flower", "Chorus Plant"). In a random tick a flower below age 5 with air
// above it
// - grows up when it stands on end stone or over air, on a single plant, or
//   on n plants when n is at most nextInt(4), nextInt(5) over end stone; the
//   cell above needs air above it and on its four sides;
// - else, below age 4, tries nextInt(4) sides, one more over end stone, each a
//   nextInt(4) of north, east, south, west: a side takes a flower one older
//   when it and the cell below it are air and so are its other three sides;
// - and turns to a plant when either took, or stops for good at age 5.
namespace circuit::gameplay::detail::growth {
namespace {
constexpr std::array<Direction, 4> sides{Direction::north, Direction::east, Direction::south, Direction::west};

bool is(RuleContext& ctx, BlockPos pos, std::string_view name) {
    return ctx.world().contains_y(pos.y) && name_of(ctx.block(pos)) == name;
}

bool open(RuleContext& ctx, BlockPos pos) { return !ctx.world().contains_y(pos.y) || ctx.block(pos).is_air(); }

bool open_around(RuleContext& ctx, BlockPos pos, std::optional<Direction> except = {}) {
    return std::ranges::all_of(sides, [&](Direction d) { return d == except || open(ctx, pos.relative(d)); });
}

bool joins(BlockState s, Direction side) {
    const auto n = name_of(s);
    return n == "chorus_plant" || n == "chorus_flower" || (side == Direction::down && n == "end_stone");
}

std::string_view key_of(Direction d) {
    switch (d) {
    case Direction::down: return "down";
    case Direction::up: return "up";
    case Direction::north: return "north";
    case Direction::south: return "south";
    case Direction::west: return "west";
    case Direction::east: return "east";
    }
    return {};
}

// A plant joined to the plants, flowers and (below it) end stone around it.
BlockState plant_at(RuleContext& ctx, BlockPos pos) {
    auto s = named(ctx, "chorus_plant");
    for (const auto d : contracts::all_directions)
        if (const auto at = pos.relative(d); ctx.world().contains_y(at.y)) s = with(s, key_of(d), joins(ctx.block(at), d) ? "true" : "false");
    return s;
}

BlockState flower(RuleContext& ctx, int age) { return with(named(ctx, "chorus_flower"), "age", std::to_string(age)); }
} // namespace

void chorus_random_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto up = pos.relative(Direction::up);
    if (!ctx.world().contains_y(up.y) || !ctx.block(up).is_air()) return;
    const int age = std::stoi(value_of(s, "age"));
    if (age >= 5) return;
    const auto below = pos.relative(Direction::down);
    bool rises = false, rooted = false;
    if (is(ctx, below, "end_stone")) {
        rises = true;
    } else if (is(ctx, below, "chorus_plant")) {
        int height = 1;
        for (; height < 5; ++height) {
            const BlockPos under{pos.x, pos.y - height - 1, pos.z};
            if (is(ctx, under, "chorus_plant")) continue;
            rooted = is(ctx, under, "end_stone");
            break;
        }
        rises = height < 2 || height <= ctx.random_int(rooted ? 5 : 4);
    } else {
        rises = open(ctx, below);
    }
    if (rises && open_around(ctx, up) && open(ctx, up.relative(Direction::up))) {
        set_block(ctx, pos, plant_at(ctx, pos));
        set_block(ctx, up, flower(ctx, age));
        return;
    }
    bool branched = false;
    if (age < 4) {
        const int tries = ctx.random_int(4) + (rooted ? 1 : 0);
        for (int i = 0; i < tries; ++i) {
            const auto d = sides[static_cast<std::size_t>(ctx.random_int(4))];
            const auto to = pos.relative(d);
            if (!open(ctx, to) || !open(ctx, to.relative(Direction::down)) || !open_around(ctx, to, contracts::opposite(d))) continue;
            set_block(ctx, to, flower(ctx, age + 1));
            branched = true;
        }
    }
    set_block(ctx, pos, branched ? plant_at(ctx, pos) : flower(ctx, 5));
}

// A plant stands on a plant or end stone, or holds to a plant beside it that
// does, then with air above or below itself. A flower stands on either, or
// over air holds to exactly one plant beside it with its other sides air.
bool chorus_supported(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto below = pos.relative(Direction::down);
    if (is(ctx, below, "chorus_plant") || is(ctx, below, "end_stone")) return name_of(s) == "chorus_flower" || [&] {
        const bool enclosed = !open(ctx, pos.relative(Direction::up)) && !open(ctx, below);
        return !enclosed || std::ranges::none_of(sides, [&](Direction d) { return is(ctx, pos.relative(d), "chorus_plant"); });
    }();
    if (name_of(s) == "chorus_flower") {
        if (!open(ctx, below)) return false;
        int plants = 0;
        for (const auto d : sides) {
            if (is(ctx, pos.relative(d), "chorus_plant")) ++plants;
            else if (!open(ctx, pos.relative(d))) return false;
        }
        return plants == 1;
    }
    const bool enclosed = !open(ctx, pos.relative(Direction::up)) && !open(ctx, below);
    for (const auto d : sides) {
        const auto beside = pos.relative(d);
        if (!is(ctx, beside, "chorus_plant")) continue;
        if (enclosed) return false;
        const auto under = beside.relative(Direction::down);
        if (is(ctx, under, "chorus_plant") || is(ctx, under, "end_stone")) return true;
    }
    return false;
}

void chorus_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d) {
    const bool plant = name_of(s) == "chorus_plant";
    if ((plant || d != Direction::up) && !chorus_supported(ctx, pos, s)) {
        schedule(ctx, TickList::block, pos, BlockType::other, 1, 0);
        if (plant) return;
    }
    if (plant) set_block_quiet(ctx, pos, with(s, key_of(d), joins(ctx.block(pos.relative(d)), d) ? "true" : "false"));
}

} // namespace circuit::gameplay::detail::growth
