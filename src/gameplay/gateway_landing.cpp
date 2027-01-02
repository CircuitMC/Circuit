// SPDX-License-Identifier: AGPL-3.0-only
#include "gateway.hpp"
#include "end_arena.hpp"
#include "internal.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::gameplay::detail::gates {
namespace {
using contracts::ChunkPos;
using contracts::chunk_of;

BlockState material(std::string_view name) {
    const auto id = registry::find_block(registry::releases().front(), name).value();
    return BlockState::registered(registry::block(id).default_state);
}

bool full(BlockState cell) {
    if (cell.is_air() || cell.is_unloaded()) return false;
    const auto state = physics::registry_state_of(cell);
    return state && registry::collision(*state) == registry::Collision::full;
}

// Search the entire square for the highest qualifying surface. Ties
// favor the western column, then its northernmost eligible position.
std::optional<BlockPos> surface(RuleContext& ctx, BlockPos start, int reach, bool island) {
    static const auto bedrock = material("bedrock");
    std::optional<BlockPos> result;
    for (int x = start.x - reach; x <= start.x + reach; ++x) {
        for (int z = start.z - reach; z <= start.z + reach; ++z) {
            if (!island && x == start.x && z == start.z) continue;
            if (!contracts::within_border(BlockPos{x, start.y, z})) continue;
            const auto top = ctx.column_top(x, z);
            if (!top) continue;
            // The lowest layer does not count (probe travel/gateways).
            const int from = result ? result->y + 1 : ctx.world().min_y + 1;
            for (int y = *top; y >= from; --y) {
                const BlockPos p{x, y, z};
                const auto state = ctx.block(p);
                if ((!island && state == bedrock) || !full(state)) continue;
                result = p;
                break;
            }
        }
    }
    return result;
}

bool occupied(RuleContext& ctx, ChunkPos c) {
    for (int z = c.z * 16; z < c.z * 16 + 16; ++z)
        for (int x = c.x * 16; x < c.x * 16 + 16; ++x)
            if (ctx.column_top(x, z).value_or(0) >= 16) return true;
    return false;
}

bool shelf(RuleContext& ctx, ChunkPos c) {
    static const auto stone = material("end_stone");
    for (int z = c.z * 16; z < c.z * 16 + 16; ++z)
        for (int x = c.x * 16; x < c.x * 16 + 16; ++x) {
            const auto top = ctx.column_top(x, z).value_or(0);
            for (int y = top; y >= 30; --y)
                if (ctx.block({x,y,z}) == stone && !full(ctx.block({x,y+1,z})) &&
                    !full(ctx.block({x,y+2,z}))) return true;
        }
    return false;
}

// Use a position-local stream so generating a fallback island does not
// perturb the active level's weather, spawning or random tick sequence.
void make_island(RuleContext& ctx, BlockPos p) {
    static const auto stone = material("end_stone");
    const std::uint64_t packed = (static_cast<std::uint64_t>(p.x) << 38) |
        ((static_cast<std::uint64_t>(p.z) & 0x3ffffffULL) << 12) | (p.y & 4095);
    LevelRandom random(std::bit_cast<std::int64_t>(packed));
    float radius = 4.f + random.next_int(3);
    while (radius > .5f) {
        const int edge = static_cast<int>(std::ceil(radius));
        for (int z = -edge; z <= edge; ++z)
            for (int x = -edge; x <= edge; ++x)
                if (x*x + z*z <= (radius+1)*(radius+1))
                    set_block(ctx, {p.x+x, p.y, p.z+z}, stone);
        --p.y;
        radius -= .5f + random.next_int(2);
    }
}

std::optional<BlockPos> outer(RuleContext& ctx, BlockPos source) {
    if (ctx.dimension() != contracts::DimensionId::the_end || !ctx.available_block_entity_order()) return {};
    const auto distance = std::hypot(double(source.x), double(source.z));
    const double x = distance ? source.x / distance : 0.;
    const double z = distance ? source.z / distance : 0.;
    const auto point = [&](int r) {
        return BlockPos{int(std::floor(x*r)), 75, int(std::floor(z*r))};
    };
    const auto available = [&](ChunkPos c) { return ctx.chunk_generation(c) || ctx.hold_gateway(c); };
    int radius = 1024;
    for (int i = 0; i < 16; ++i) {
        const auto c = chunk_of(point(radius));
        if (!available(c)) return {};
        if (!occupied(ctx, c)) break;
        radius -= 16;
    }
    for (int i = 0; i < 16; ++i) {
        const auto c = chunk_of(point(radius));
        if (!available(c)) return {};
        if (occupied(ctx, c)) break;
        radius += 16;
    }
    const auto c = chunk_of(point(radius));
    if (!ctx.hold_gateway(c)) return {};
    BlockPos anchor{16*c.x+15, 75, 16*c.z+15};
    if (!shelf(ctx, c)) {
        anchor = {int(std::floor(x*radius+.5)), 75, int(std::floor(z*radius+.5))};
        make_island(ctx, anchor);
    }
    const auto at = surface(ctx, anchor, 16, true).value_or(anchor).relative(Direction::up, 10);
    if (!ctx.world().contains_y(at.y + 2) || at == source) return {};
    arena::place_gateway(ctx, at);
    auto* box = ctx.block_entity(at);
    if (!box || !box->gateway) return {};
    box->gateway->exit = source;
    return at;
}
} // namespace

std::optional<BlockPos> landing(RuleContext& ctx, BlockPos source) {
    const auto* box = ctx.peek_block_entity(source);
    if (!box || !box->gateway || box->gateway->cooldown || !gateway::block(ctx.block(source))) return {};
    const auto snapshot = *box->gateway;
    auto exit = snapshot.exit;
    if (!exit) {
        exit = outer(ctx, source);
        if (!exit) return {};
        auto* linked = ctx.block_entity(source);
        if (!linked || !linked->gateway) return {};
        linked->gateway->exit = exit;
        ctx.record(contracts::TraceKind::gateway_link, source, exit->x, exit->y, exit->z);
    }
    if (!in_world(ctx.world(), *exit) || !ctx.hold_gateway(chunk_of(*exit))) return {};
    if (snapshot.exact) return exit;
    const auto floor = surface(ctx, *exit, 5, false);
    const auto to = floor ? floor->relative(Direction::up) : exit->relative(Direction::up, 3);
    return in_world(ctx.world(), to) ? std::optional{to} : std::nullopt;
}
} // namespace circuit::gameplay::detail::gates
