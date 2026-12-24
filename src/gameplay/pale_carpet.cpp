// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include <array>

// The walls of pale moss carpets (pale_carpet, pale_carpet_walls; the official
// 1.21.8 server). Each shape update, from whatever side, settles them:
// - a carpet on the ground has a wall over every side whose neighbor holds it,
//   tall where the wall above has that side and low elsewhere, and breaks over
//   air;
// - the wall above keeps the sides whose neighbor holds them and that the
//   carpet below has, takes no new ones, and breaks without any.
// A carpet put down by a command keeps the state it is given until then.
namespace circuit::gameplay::detail::growth {
namespace {
constexpr std::array<Direction, 4> walls{Direction::north, Direction::south, Direction::west, Direction::east};

bool carpet(BlockState s, bool bottom) { return name_of(s) == "pale_moss_carpet" && (value_of(s, "bottom") == "true") == bottom; }
bool has(BlockState s, Direction d) { return value_of(s, key_of(d)) != "none"; }
} // namespace

void carpet_shape_update(RuleContext& ctx, BlockPos pos, BlockState s) {
    const bool bottom = value_of(s, "bottom") == "true";
    const auto below = at(ctx, pos.relative(Direction::down));
    if (bottom ? below.is_air() : !carpet(below, true)) return destroy_block(ctx, pos);
    const auto above = at(ctx, pos.relative(Direction::up));
    auto next = s;
    bool any = false;
    for (const auto d : walls) {
        const bool wall = holds_side(ctx, pos.relative(d), d) && (bottom || (has(s, d) && has(below, d)));
        any |= wall;
        next = with(next, key_of(d), !wall ? "none" : bottom && carpet(above, false) && has(above, d) ? "tall" : "low");
    }
    if (!bottom && !any) destroy_block(ctx, pos);
    else if (next != s) set_block_quiet(ctx, pos, next);
}

} // namespace circuit::gameplay::detail::growth
