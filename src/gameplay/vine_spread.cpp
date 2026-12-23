// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"
#include <algorithm>
#include <array>

// Vines (vines_spread, vines_spread_many and vines_support, recorded on the
// official 1.21.8 server; minecraft.wiki "Vines"). A vine lies on up to five
// faces of its cell. A face holds on a block whose face toward it is whole; a
// side also holds under a vine that has the same side. A shape update from any
// side but below drops the faces that no longer hold, and the last one takes
// the block with it.
//
// While doVinesSpread is on, a random tick with nextInt(4) = 0 picks a
// direction with nextInt(6), in the order down, up, north, south, west, east:
// - a side the vine does not have, with fewer than five vines within 4, 1, 4
//   blocks (itself among them): a whole block there gives the vine that side;
//   air there takes a vine that goes on along the wall or turns around its
//   corner, the clockwise way first, or at nextFloat() < 0.05 one that hangs
//   under the block above;
// - up: a whole block (or nothing else to do) gives the vine its top; air takes
//   a vine, under the same limit, with each side a nextBoolean() leaves it and
//   a whole block backs;
// - down, or a side it has: air or a vine below takes each side of this vine
//   whose nextBoolean() is true.
namespace circuit::gameplay::detail::growth {
namespace {
constexpr std::array<Direction, 4> sides{Direction::north, Direction::east, Direction::south, Direction::west};
constexpr std::array<Direction, 6> picks{Direction::down, Direction::up, Direction::north, Direction::south, Direction::west, Direction::east};

// The faces of a vine as bits by Direction.
using Faces = std::uint8_t;
constexpr Faces bit(Direction d) { return static_cast<Faces>(1u << static_cast<unsigned>(d)); }
constexpr Faces side_bits = bit(Direction::north) | bit(Direction::east) | bit(Direction::south) | bit(Direction::west);

constexpr std::array<std::pair<std::string_view, Direction>, 5> keys{
    {{"east", Direction::east}, {"north", Direction::north}, {"south", Direction::south}, {"up", Direction::up}, {"west", Direction::west}}};

bool vine(BlockState s) { return s.is(BlockType::other) && name_of(s) == "vine"; }

Faces faces_of(BlockState s) {
    Faces out = 0;
    for (const auto& [k, v] : registry::properties(s.registry_state()))
        for (const auto& [key, d] : keys)
            if (k == key && v == "true") out |= bit(d);
    return out;
}

BlockState vine_with(RuleContext& ctx, Faces faces) {
    std::vector<registry::Property> props;
    for (const auto& [key, d] : keys) props.push_back({std::string(key), (faces & bit(d)) ? "true" : "false"});
    return named(ctx, "vine", props);
}

BlockState at(RuleContext& ctx, BlockPos pos) { return ctx.world().contains_y(pos.y) ? ctx.block(pos) : blocks::air(); }

// Whether a vine beside `pos`, which lies on its side `side`, holds on it.
bool backs(RuleContext& ctx, BlockPos pos, Direction side) {
    const auto s = at(ctx, pos);
    const auto face = contracts::opposite(side);
    if (face_sturdy(s, face)) return true;
    const auto state = physics::registry_state_of(s);
    return state && registry::face_covered(*state, face);
}

bool holds(RuleContext& ctx, BlockPos pos, Direction d) {
    if (d == Direction::down) return false;
    if (backs(ctx, pos.relative(d), d)) return true;
    if (d == Direction::up) return false;
    const auto above = at(ctx, pos.relative(Direction::up));
    return vine(above) && (faces_of(above) & bit(d));
}

bool sparse(RuleContext& ctx, BlockPos pos) {
    int count = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -4; dx <= 4; ++dx)
            for (int dz = -4; dz <= 4; ++dz)
                if (vine(at(ctx, {pos.x + dx, pos.y + dy, pos.z + dz})) && ++count >= 5) return false;
    return true;
}

void spread_beside(RuleContext& ctx, BlockPos pos, Faces mine, Direction d) {
    const auto to = pos.relative(d);
    if (!at(ctx, to).is_air()) {
        if (backs(ctx, to, d)) set_block(ctx, pos, vine_with(ctx, mine | bit(d)));
        return;
    }
    const std::array turns{contracts::clockwise(d), contracts::counter_clockwise(d)};
    for (const auto side : turns)
        if ((mine & bit(side)) && backs(ctx, to.relative(side), side)) {
            set_block(ctx, to, vine_with(ctx, bit(side)));
            return;
        }
    for (const auto side : turns)
        if (const auto corner = to.relative(side);
            (mine & bit(side)) && at(ctx, corner).is_air() && backs(ctx, pos.relative(side), contracts::opposite(d))) {
            set_block(ctx, corner, vine_with(ctx, bit(contracts::opposite(d))));
            return;
        }
    if (ctx.random_float() < 0.05F && backs(ctx, to.relative(Direction::up), Direction::up)) set_block(ctx, to, vine_with(ctx, bit(Direction::up)));
}
} // namespace

void vine_random_tick(RuleContext& ctx, BlockPos pos, BlockState s) {
    if (!ctx.game_rule("doVinesSpread") || ctx.random_int(4) != 0) return;
    const auto d = picks[static_cast<std::size_t>(ctx.random_int(6))];
    const auto mine = faces_of(s);
    if ((side_bits & bit(d)) && !(mine & bit(d))) {
        if (sparse(ctx, pos)) spread_beside(ctx, pos, mine, d);
        return;
    }
    if (d == Direction::up && pos.y < ctx.world().min_y + ctx.world().height - 1) {
        if (holds(ctx, pos, Direction::up)) {
            set_block(ctx, pos, vine_with(ctx, mine | bit(Direction::up)));
            return;
        }
        const auto up = pos.relative(Direction::up);
        if (ctx.block(up).is_air()) {
            if (!sparse(ctx, pos)) return;
            Faces next = mine;
            for (const auto side : sides)
                if (ctx.random_boolean() || !backs(ctx, up.relative(side), side)) next &= static_cast<Faces>(~bit(side));
            if (next & side_bits) set_block(ctx, up, vine_with(ctx, next & side_bits));
            return;
        }
    }
    if (pos.y <= ctx.world().min_y) return;
    const auto down = pos.relative(Direction::down);
    const auto below = ctx.block(down);
    if (!below.is_air() && !vine(below)) return;
    const Faces old = below.is_air() ? Faces{0} : faces_of(below);
    Faces next = old;
    for (const auto side : sides)
        if (ctx.random_boolean() && (mine & bit(side))) next |= bit(side);
    if (next != old && (next & side_bits)) set_block(ctx, down, vine_with(ctx, next));
}

void vine_shape_update(RuleContext& ctx, BlockPos pos, BlockState s, Direction d) {
    if (d == Direction::down) return;
    const auto mine = faces_of(s);
    Faces kept = 0;
    for (const auto& [key, side] : keys)
        if ((mine & bit(side)) && holds(ctx, pos, side)) kept |= bit(side);
    if (!kept) destroy_block(ctx, pos);
    else if (kept != mine) set_block_quiet(ctx, pos, vine_with(ctx, kept));
}

} // namespace circuit::gameplay::detail::growth
