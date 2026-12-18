// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include <utility>

// Eye insertion and activation measured on both releases. The rim has
// four independent three-block edges. The corners are unconstrained.
namespace circuit::gameplay::detail {
namespace {
struct Edge {
    Direction inward;
    BlockState empty;
    BlockState filled;
};

const auto& edges() {
    static const auto directions = [] {
        const auto block = registry::find_block(registry::releases().front(), "end_portal_frame").value();
        const auto edge = [&](Direction d, const char* facing) {
            const auto state = [&](const char* eye) {
                const std::array properties{registry::Property{"facing", facing}, registry::Property{"eye", eye}};
                return BlockState::registered(registry::state_of(block, properties).value());
            };
            return Edge{d, state("false"), state("true")};
        };
        return std::array{edge(Direction::north, "north"), edge(Direction::east, "east"),
                          edge(Direction::south, "south"), edge(Direction::west, "west")};
    }();
    return directions;
}

bool complete(RuleContext& ctx, BlockPos center) {
    for (const auto& edge : edges()) {
        const auto middle = center.relative(edge.inward, -2);
        for (int i = -1; i <= 1; ++i)
            if (ctx.block(middle.relative(contracts::clockwise(edge.inward), i)) != edge.filled)
                return false;
    }
    return true;
}

void activate(RuleContext& ctx, BlockPos center) {
    static const auto portal = [] {
        const auto id = registry::find_block(registry::releases().front(), "end_portal").value();
        return BlockState::registered(registry::block(id).default_state);
    }();
    const bool destroy = ctx.bundle().schema.content_release == "1.21.8";
    const bool drop = destroy && ctx.game_rule("doTileDrops") != 0;
    // 772 also breaks existing portal blocks and emits the previous
    // state for each occupied cell. 769 overwrites without this event.
    for (int x = -1; x <= 1; ++x)
        for (int z = -1; z <= 1; ++z) {
            const auto p = center.relative(Direction::east, x).relative(Direction::south, z);
            const auto was = ctx.block(p);
            if (destroy && !was.is_air()) {
                ctx.record(contracts::TraceKind::level_event, p, 2001, was.raw());
                if (drop)
                    for (auto& stack : block_drops(ctx, p, was, {}, true)) pop_resource(ctx, p, std::move(stack));
                set_block(ctx, p, blocks::air());
            }
            set_block(ctx, p, portal);
        }
    ctx.record(contracts::TraceKind::level_event, center, 1038, 0, ctx.game_rule("globalSoundEvents") != 0);
}
} // namespace

bool has_portal_eye(BlockState s) {
    if (s.is(BlockType::other))
        for (const auto& edge : edges())
            if (edge.filled == s) return true;
    return false;
}

bool accepts_portal_eye(BlockState s) {
    if (s.is(BlockType::other))
        for (const auto& edge : edges())
            if (edge.empty == s) return true;
    return false;
}

void insert_eye(RuleContext& ctx, BlockPos at, BlockState clicked) {
    for (const auto& edge : edges()) {
        if (edge.empty != clicked) continue;
        set_block(ctx, at, edge.filled);
        container_changed(ctx, at);
        ctx.record(contracts::TraceKind::level_event, at, 1503);
        const auto across = at.relative(edge.inward, 2);
        // The known facing leaves only three candidates. A missing
        // column reads as unloaded and fails the rim check.
        for (int n = -1; n <= 1; ++n) {
            const auto center = across.relative(contracts::clockwise(edge.inward), n);
            if (complete(ctx, center)) {
                activate(ctx, center);
                break;
            }
        }
        return;
    }
}
} // namespace circuit::gameplay::detail
