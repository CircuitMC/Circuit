// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "nether_travel.hpp"

// Rectangular obsidian frames, measured on both releases. The two
// horizontal axes compete at an intersection. The X plane wins even
// when the other frame was built first. The corner blocks are optional.
namespace circuit::gameplay::detail {
BlockState nether_portal(Direction along) {
    static const auto block = registry::find_block(registry::releases().front(), "nether_portal").value();
    static const auto x = BlockState::registered(registry::state_of(block, std::array{registry::Property{"axis", "x"}}).value());
    static const auto z = BlockState::registered(registry::state_of(block, std::array{registry::Property{"axis", "z"}}).value());
    return along == Direction::east ? x : z;
}

namespace {
constexpr int max_span = 21;

struct Frame {
    BlockPos origin;
    int width;
    int height;
};

// Find the bottom edge through the selected cell, then the left jamb.
// Scan every row before writing. The roof needs no side or corner check.
std::optional<Frame> frame(RuleContext& ctx, BlockPos at, Direction along, bool lit) {
    const auto back = contracts::opposite(along);
    const auto inside = [lit, along](BlockState s) {
        if (lit) return s == nether_portal(along);
        return s.is_air() || is_fire(s) || is_soul_fire(s);
    };
    auto origin = at;
    for (auto d : {Direction::down, back}) {
        for (int n = 0;; ++n) {
            const auto next = origin.relative(d);
            const auto s = ctx.block(next);
            if (s.is(BlockType::obsidian)) break;
            if (!inside(s) || n + 1 == max_span) return {};
            origin = next;
        }
    }

    int width = 0;
    while (width <= max_span) {
        const auto p = origin.relative(along, width);
        const auto s = ctx.block(p);
        if (s.is(BlockType::obsidian)) break;
        if (!inside(s) || !ctx.block(p.relative(Direction::down)).is(BlockType::obsidian)) return {};
        ++width;
    }
    if (width < 2 || width > max_span) return {};

    for (int height = 1; height <= max_span; ++height) {
        const auto row = origin.relative(Direction::up, height);
        const bool roof = ctx.block(row).is(BlockType::obsidian);
        if (!roof && (!ctx.block(row.relative(back)).is(BlockType::obsidian) ||
                      !ctx.block(row.relative(along, width)).is(BlockType::obsidian))) return {};
        for (int i = 0; i < width; ++i) {
            const auto cell = ctx.block(row.relative(along, i));
            if (roof ? !cell.is(BlockType::obsidian) : !inside(cell)) return {};
        }
        if (roof) {
            if (height < 3) return {};
            return Frame{origin, width, height};
        }
    }
    return {};
}
} // namespace

bool can_light_portal(RuleContext& ctx, BlockPos pos, Direction face) {
    if (!contracts::has_player_rules(ctx.bundle().rules->id) || ctx.dimension() == contracts::DimensionId::the_end) return false;
    if (face == Direction::down)
        return frame(ctx, pos, Direction::east, false) || frame(ctx, pos, Direction::south, false);
    if (!contracts::is_horizontal(face)) return false;
    const bool x = face == Direction::east || face == Direction::west;
    return frame(ctx, pos, x ? Direction::east : Direction::south, false).has_value();
}

bool ignite_portal(RuleContext& ctx, BlockPos pos) {
    if (!contracts::has_player_rules(ctx.bundle().rules->id) || ctx.dimension() == contracts::DimensionId::the_end)
        return false;
    for (auto along : {Direction::east, Direction::south}) {
        const auto opening = frame(ctx, pos, along, false);
        if (!opening) continue;
        const auto state = nether_portal(along);
        // A fire above the bottom row may have no ordinary support.
        // Replace it before adjacent writes can send it a shape update.
        set_block_quiet(ctx, pos, state);
        // In packet groups with colliding local indices the first
        // write distinguishes X before Y before Z on both releases.
        const int dx = along == Direction::east ? opening->width : 1;
        const int dz = along == Direction::south ? opening->width : 1;
        for (int z = 0; z < dz; ++z)
            for (int y = 0; y < opening->height; ++y) {
                const auto row = opening->origin.relative(Direction::south, z).relative(Direction::up, y);
                for (int x = 0; x < dx; ++x)
                    set_block_quiet(ctx, row.relative(Direction::east, x), state);
            }
        return true;
    }
    return false;
}

void portal_shape_update(RuleContext& ctx, BlockPos pos, BlockState current, Direction from) {
    if (!contracts::has_player_rules(ctx.bundle().rules->id)) return;
    const auto along = current == nether_portal(Direction::east) ? Direction::east : Direction::south;
    if (current != nether_portal(along)) return;
    if (contracts::is_horizontal(from) && from != along && from != contracts::opposite(along)) return;
    const auto neighbor = ctx.block(pos.relative(from));
    // A portal can be in the middle of filling its own rectangle.
    if (neighbor == nether_portal(Direction::east) || neighbor == nether_portal(Direction::south)) return;
    if (neighbor.is(BlockType::obsidian) && frame(ctx, pos, along, true)) return;
    ctx.record(TraceKind::level_event, pos, 2001, current.raw());
    set_block(ctx, pos, blocks::air());
}
} // namespace circuit::gameplay::detail
