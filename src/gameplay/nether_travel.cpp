// SPDX-License-Identifier: AGPL-3.0-only
#include "nether_travel.hpp"
#include "entity_travel.hpp"
#include "internal.hpp"
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>

namespace circuit::gameplay::detail {
using contracts::Direction;

bool is_nether_portal(BlockState cell) {
    return cell == nether_portal(Direction::east) || cell == nether_portal(Direction::south);
}

std::optional<NetherOpening> nether_opening(BlockPos at, const PortalReader& read) {
    const auto state = read(at);
    if (!is_nether_portal(state)) return {};
    const auto along = state == nether_portal(Direction::east) ? Direction::east : Direction::south;
    // A command can put portal blocks in a shape that is not an
    // ignitable frame. Intersect vertical runs across each possible
    // interval through the point of interest. Do not require a rim.
    constexpr int span = 21;
    struct Run { int below{}, above{}; };
    std::array<Run, 2 * span - 1> runs{};
    int first = 0, last = 0;
    while (first > 1 - span && read(at.relative(along, first - 1)) == state) --first;
    while (last < span - 1 && read(at.relative(along, last + 1)) == state) ++last;
    for (int i = first; i <= last; ++i) {
        auto& line = runs[i + span - 1];
        const auto base = at.relative(along, i);
        while (line.below < span - 1 && read(base.relative(Direction::down, line.below + 1)) == state) ++line.below;
        while (line.above < span - 1 && read(base.relative(Direction::up, line.above + 1)) == state) ++line.above;
    }
    NetherOpening best{at, along, 1, 1};
    for (int i = first; i <= 0; ++i) {
        int below = span - 1, above = span - 1;
        for (int j = i; j <= last && j - i < span; ++j) {
            const auto line = runs[j + span - 1];
            below = std::min(below, line.below);
            above = std::min(above, line.above);
            if (j < 0) continue;
            const auto w = j - i + 1, h = std::min(span, below + 1 + above);
            if (w * h <= best.width * best.height) continue;
            best = {at.relative(along, i).relative(Direction::down, below), along, w, h};
        }
    }
    return best;
}

bool nether_closed(const RuleContext& ctx) {
    return ctx.dimension() == contracts::DimensionId::overworld && !ctx.host_rules().nether;
}

PortalSearch::PortalSearch(contracts::DimensionId destination, Vec3 position, std::int32_t limit, contracts::BorderEdges border)
    : border_(border) {
    const bool entering = destination == contracts::DimensionId::the_nether;
    const double scale = entering ? 0.125 : 8.;
    radius_ = entering ? 16 : 128;
    const auto horizontal = [scale, bound = double(std::min(arrival_edge, limit))](double n) {
        return std::clamp(n * scale, -bound, bound - 1.);
    };
    // First the scale, then the nearest point inside the border. A border
    // beyond the last arrival columns cannot take the target there.
    target_ = arrival_site(contracts::block_of(border.clamp({horizontal(position.x), position.y, horizontal(position.z)})));
}

void PortalSearch::consider(BlockPos p) {
    if (!arrival_fits(p) || !border_.contains(p)) return;
    if (std::abs(p.x - target_.x) > radius_ || std::abs(p.z - target_.z) > radius_) return;
    const auto key = [this](BlockPos a) {
        const auto dx = a.x - target_.x, dz = a.z - target_.z;
        const auto dy = std::int64_t{a.y} - target_.y;
        // Give equal-height ties the same answer regardless of column
        // storage, load order, or the enumeration used by the oracle.
        return std::tuple{dx * dx + dz * dz + dy * dy, a.y, a.x, a.z};
    };
    if (!nearest_ || key(p) < key(*nearest_)) nearest_ = p;
}

namespace {
BlockPos offset_in_gate(BlockPos base, Direction along, int side, int height, int depth = 0) {
    return base.relative(along, side).relative(Direction::up, height)
               .relative(along == Direction::east ? Direction::south : Direction::east, depth);
}

// A new frame stands on any solid state but a cobweb, whatever its shape, and takes the
// place of plants, snow and fire but not of a fluid (both official servers, travel/ground).
bool carries_gate(BlockState s) {
    const auto state = physics::registry_state_of(s);
    if (!state || !registry::solid(*state)) return false;
    const auto name = registry::game_name(*registry::block_of(*state));
    return name != "cobweb" && name != "bamboo_sapling";
}
bool yields_to_gate(BlockState s) {
    return s.is_air() || (block_replaceable(s) && !holds_water_fluid(s) && !is_lava(s));
}
} // namespace

NetherOpening build_nether_gate(RuleContext& ctx, BlockPos target, Direction along, std::vector<contracts::ChunkPos> unread) {
    const auto shape = ctx.world();
    const int ceiling = ctx.dimension() == contracts::DimensionId::the_nether ? 127 : shape.min_y + shape.height - 1;
    // A free standing frame needs four columns of support. Prefer
    // space for an unobstructed approach on both sides of the plane.
    const auto clear = [&](BlockPos origin, int depth) {
        for (int u = -1; u <= 2; ++u) {
            const auto floor = offset_in_gate(origin, along, u, -1, depth);
            if (!contracts::within_border(floor) || !carries_gate(ctx.block(floor))) return false;
            for (int v = 1; v <= 4; ++v)
                if (!yields_to_gate(ctx.block(floor.relative(Direction::up, v)))) return false;
        }
        return true;
    };
    const auto distance = [target](BlockPos p) {
        const auto dx = p.x - target.x, dz = p.z - target.z;
        const auto dy = std::int64_t{p.y} - target.y;
        return dx * dx + dz * dz + dy * dy;
    };
    // Both feet of the opening stay within the largest world size.
    const auto inside = [limit = ctx.host_rules().size](BlockPos p) {
        return p.x >= -limit && p.x < limit && p.z >= -limit && p.z < limit;
    };
    std::optional<BlockPos> open, narrow;
    const auto border = ctx.border();
    // Visit concentric rings. Once the next ring cannot beat an open
    // site there is no need to read any more columns.
    const auto inspect = [&](int dx, int dz) {
        const int x = target.x + dx, z = target.z + dz;
        // Both columns of the opening lie inside the border (observed: 88 and
        // not 89 for an edge at 90, while the frame stands on the edge).
        const BlockPos column{x, 0, z};
        if (!inside(column) || !inside(column.relative(along)) || !border.contains(column) || !border.contains(column.relative(along))) return;
        if (std::erase(unread, contracts::chunk_of(column)) || (open && dx * dx + dz * dz >= distance(*open))) return;
        int clearance{};
        // The topmost cell stays free: ground at 122 carries a frame in the Nether, at 123 not.
        for (int y = ceiling - 1; y >= shape.min_y; --y) {
            const BlockPos base{x, y + 1, z};
            if (open && base.y < target.y && distance(base) >= distance(*open)) break;
            const auto block = ctx.block({x, y, z});
            if (yields_to_gate(block)) {
                ++clearance;
                continue;
            }
            if (clearance >= 4 && carries_gate(block) && (!open || distance(base) < distance(*open)) && clear(base, 0)) {
                if (clear(base, -1) && clear(base, 1)) open = base;
                else if (!narrow || distance(base) < distance(*narrow)) narrow = base;
            }
            clearance = 0;
        }
    };
    inspect(0, 0);
    for (int r = 1; r <= 16 && (!open || r * r < distance(*open)); ++r) {
        for (int i = -r + 1; i <= r; ++i) inspect(r, i);
        for (int i = r - 1; i >= -r; --i) inspect(i, r);
        for (int i = r - 1; i >= -r; --i) inspect(-r, i);
        for (int i = -r + 1; i <= r; ++i) inspect(i, -r);
    }
    BlockPos origin;
    if (open || narrow) {
        origin = open ? *open : *narrow;
    } else {
        // In the void the upper and lower limits leave room for
        // the whole frame. Its two central feet get a landing on
        // each side. The remaining four corners are in the frame.
        origin = target.relative(contracts::opposite(along));
        origin.y = std::clamp(target.y, 70, ceiling - 9);
        for (int u = 0; u < 2; ++u) for (int d = -1; d <= 1; ++d)
            for (int v = -1; v < 3; ++v)
                set_block(ctx, offset_in_gate(origin, along, u, v, d), v == -1 ? blocks::obsidian() : blocks::air());
    }
    for (int u = -1; u <= 2; ++u)
        for (int v = -1; v <= 3; ++v)
            if (u == -1 || u == 2 || v == -1 || v == 3)
                set_block(ctx, offset_in_gate(origin, along, u, v), blocks::obsidian());
    for (int u = 0; u < 2; ++u)
        for (int v = 0; v < 3; ++v)
            set_block_quiet(ctx, offset_in_gate(origin, along, u, v), nether_portal(along));
    return {origin, along, 2, 3};
}

Vec3 gate_position(Vec3 p, double width, double height, std::optional<NetherOpening> from, NetherOpening to) {
    double across = 0.5, above = 0., depth = 0.5;
    const auto along = from ? from->along : Direction::east;
    if (from) {
        const auto corner = from->origin;
        const double x = p.x - corner.x, z = p.z - corner.z;
        const double offset = along == Direction::east ? x : z;
        // A body that fills the opening comes out in its middle, or on its floor.
        if (from->width > width) across = std::clamp((offset - width / 2) / (from->width - width), 0., 1.);
        if (from->height > height) above = std::clamp((p.y - corner.y) / (from->height - height), 0., 1.);
        // A fast body can be past the opening, and both official servers keep
        // that distance. One moved further away since it touched the portal
        // has to land in the three columns beside its own that the arrival
        // ticket loads (probe travel/nether: 40 blocks).
        constexpr double reach = 48.;
        depth = std::clamp(along == Direction::east ? z : x, -reach, reach);
    }
    const auto u = across * (to.width - width) + width / 2;
    const auto v = above * (to.height - height);
    const auto dest = to.origin;
    return to.along == Direction::east
        ? Vec3{dest.x + u, dest.y + v, dest.z + depth}
        : Vec3{dest.x + depth, dest.y + v, dest.z + u};
}

float nether_arrival(Entity& e, std::optional<NetherOpening> from, NetherOpening to) {
    const auto box = entity_box(e);
    auto feet = e.position;
    if (from && travel::centered(e))
        (from->along == Direction::east ? feet.z : feet.x) = (from->along == Direction::east ? from->origin.z : from->origin.x) + 0.5;
    e.position = gate_position(feet, box.max_x - box.min_x, box.max_y - box.min_y, from, to);
    const bool turned = (from ? from->along : Direction::east) != to.along;
    if (turned) {
        const auto velocity = e.velocity;
        e.velocity = {-velocity.z, velocity.y, velocity.x};
        travel::turn(e, 90.f);
    }
    e.on_ground = false;
    travel::start_cooldown(e);
    return turned ? 90.f : 0.f;
}
} // namespace circuit::gameplay::detail
