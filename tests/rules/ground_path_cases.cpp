// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/ground_path.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <limits>

namespace {
using namespace circuit::gameplay::animal;
using namespace circuit::contracts;
using circuit::test::require;

constexpr GroundLimits cow{{0.9F, 1.4F}, 1, 3, 8, 512};

GroundView course(int delta) {
    return {{-64, 384}, [](ChunkPos) { return true; }, [=](BlockPos p) {
        return p.y < (p.x < 0 ? 0 : delta) ? GroundCell::solid : GroundCell::open;
    }};
}

CIRCUIT_TEST("ground paths test full-height entrances and step and drop sweeps") {
    constexpr BlockPos start{-3, 0, -1};
    for (int dy : {-4, -3, -2, -1, 0, 1, 2}) {
        const BlockPos goal{3, dy, -1};
        const auto route = ground_path(course(dy), cow, start, goal);
        const bool can = dy >= -3 && dy <= 1;
        require(route.end == (can ? PathEnd::reached : PathEnd::blocked), "vertical reach");
        require(route.nodes.front() == start && route.nodes.back() == (can ? goal : BlockPos{-1, 0, -1}),
                "stop at the nearest reachable cell");
    }
    for (const auto dy : {-1, 1}) {
        auto terrain = course(dy);
        terrain.read = [base = terrain.read, dy](BlockPos p) {
            if (p.y == 2 - (dy < 0) && p.x == (dy < 0 ? 0 : -1)) return GroundCell::solid;
            return base(p);
        };
        const auto route = ground_path(terrain, cow, start, {3, dy, -1});
        require(route.end == PathEnd::blocked, "a low ceiling prevents rising or crossing the lip of a drop");
    }
}

CIRCUIT_TEST("ground paths fit the entire body and never cross diagonal corners") {
    auto world = course(0);
    world.read = [base = world.read](BlockPos p) {
        return !p.x && (p.z || p.y >= 2) ? GroundCell::solid : base(p);
    };
    const auto walk = [&](GroundLimits rules) { return ground_path(world, rules, {-3, 0, 0}, {3, 0, 0}); };
    require(walk(cow).end == PathEnd::reached, "one-wide two-high opening");
    auto large = cow;
    large.body.width = 1.01F;
    require(walk(large).end == PathEnd::blocked, "the shoulders hit both sides");
    large.body = {0.9F, 2.01F};
    require(walk(large).end == PathEnd::blocked, "the head hits the lintel");
    world.read = [](BlockPos p) {
        if (p.y < 0) return GroundCell::solid;
        return p.x == p.z ? GroundCell::open : GroundCell::barrier;
    };
    const auto trapped = ground_path(world, cow, {}, {1, 0, 1});
    require(trapped.end == PathEnd::blocked && trapped.nodes.size() == 1, "no diagonal tunneling");
}

CIRCUIT_TEST("missing columns stay unread and a later opening yields the same route from either side") {
    bool west = true, east = false;
    auto terrain = course(0);
    terrain.available = [&](ChunkPos c) { return c.x < 0 ? west : east; };
    terrain.read = [base = terrain.read, &terrain](BlockPos p) {
        require(terrain.available(chunk_of(p)), "an unavailable column must never be queried");
        return base(p);
    };
    const auto route = [&](int a, int b) { return ground_path(terrain, cow, {a, 0, -16}, {b, 0, -16}); };
    require(route(-2, 1).end == PathEnd::incomplete, "unknown eastern side");
    east = true;
    const auto both = route(-2, 1);
    require(both.end == PathEnd::reached && both.nodes.size() == 4, "seam traversal");
    west = false;
    require(route(1, -2).end == PathEnd::incomplete && route(-2, 1).nodes.empty(), "unknown western side");
    west = true;
    auto reversed = route(1, -2);
    std::ranges::reverse(reversed.nodes);
    require(route(-2, 1).nodes == both.nodes && reversed.nodes == both.nodes, "recompute without a cached miss");
}

CIRCUIT_TEST("ground paths bound exploration and invalidate unusable geometry before reading terrain") {
    auto terrain = course(0);
    int reads = 0;
    terrain.read = [&](BlockPos p) {
        ++reads;
        require(within_border(p) && p.y >= -64 && p.y < 320, "no out-of-range callback");
        return p.y < 0 ? GroundCell::solid : GroundCell::open;
    };
    auto limited = cow;
    limited.budget = 0;
    require(ground_path(terrain, limited, {}, {}).end == PathEnd::invalid, "zero budget");
    auto bad = cow;
    bad.body.height = std::numeric_limits<float>::quiet_NaN();
    require(ground_path(terrain, bad, {}, {}).end == PathEnd::invalid, "invalid dimensions");
    require(ground_path(terrain, cow, {INT32_MIN, 0, 0}, {}).end == PathEnd::invalid && reads == 0, "reject before reads");
    limited.budget = 2;
    const auto short_path = ground_path(terrain, limited, {-world_border, 0, 0}, {0, 0, 0});
    require(short_path.end == PathEnd::exhausted && short_path.expanded == 2, "stop on budget");
    const auto reached = ground_path(terrain, cow, {}, {});
    require(reached.end == PathEnd::reached && reached.nodes.size() == 1, "already there");
}

CIRCUIT_TEST("ground travel charges cardinal, diagonal and vertical edges before extending a path") {
    auto local = cow;
    local.travel = 4;
    const auto reach = [&](BlockPos end, int rise = 0) {
        return ground_path(course(rise), local, {-2, 0, 0}, end);
    };
    require(reach({2, 0, 0}).end == PathEnd::reached && reach({3, 0, 0}).end == PathEnd::blocked,
            "the exact limit is inclusive");
    require(reach({0, 0, 2}).end == PathEnd::reached && reach({1, 0, 3}).end == PathEnd::blocked,
            "count diagonal effort rather than the bounding box");
    require(reach({1, 1, 0}, 1).end == PathEnd::reached && reach({1, -2, 0}, -2).end == PathEnd::blocked,
            "the same search includes the elevation change");
    require(ground_path(course(-2), cow, {-2, 0, 0}, {1, -2, 0}).end == PathEnd::reached, "optional limit");

    auto map = course(0);
    map.available = [](ChunkPos c) { return c.x < 0; };
    map.read = [read = map.read](BlockPos p) {
        require(p.x < 0 && p.x >= -9 && std::abs(p.z) <= 4, "no sample beyond the reachable envelope");
        return read(p);
    };
    const auto bounded = ground_path(map, local, {-5, 0, 0}, {1, 0, 0});
    require(bounded.end == PathEnd::blocked && bounded.nodes.back() == BlockPos{-1, 0, 0},
            "an exhausted local approach never samples the next column");
    const auto exposed = ground_path(course(0), local, {-5, 0, 0}, {1, 0, 0});
    require(exposed.nodes == bounded.nodes, "loading the distant column cannot uncover a longer route");
}

CIRCUIT_TEST("ground step rejects a newly blocked diagonal even when a detour exists") {
    auto map = course(0);
    require(ground_step(map, cow, {}, 1, 1) == BlockPos{1, 0, 1}, "open diagonal");
    map.read = [base = map.read](BlockPos p) {
        return p == BlockPos{1, 0, 0} ? GroundCell::barrier : base(p);
    };
    const auto path = ground_path(map, cow, {}, {1, 0, 1});
    require(path.end == PathEnd::reached && path.nodes.size() == 3 && path.nodes[1] == BlockPos{0, 0, 1},
            "a two-edge route still exists");
    require(!ground_step(map, cow, {}, 1, 1), "the old heading would cut the new corner");
    require(ground_step(course(1), cow, {-1, 0, 0}, 1, 0) == BlockPos{0, 1, 0} &&
            ground_step(course(-3), cow, {-1, 0, 0}, 1, 0) == BlockPos{0, -3, 0} &&
            !ground_step(course(-4), cow, {-1, 0, 0}, 1, 0), "height is resolved on the current surface");
}

CIRCUIT_TEST("ground step bounds a cached route before any out-of-range read") {
    auto map = course(0);
    map.available = [](ChunkPos c) { return c.x == 0 && c.z == 0; };
    map.read = [base = map.read](BlockPos p) {
        require(chunk_of(p) == ChunkPos{}, "no neighboring column read");
        return base(p);
    };
    auto limited = cow;
    limited.travel = 1;
    require(!ground_step(map, limited, {15, 0, 15}, 1, 0) &&
            !ground_step(map, limited, {10, 0, 10}, 1, 1) &&
            !ground_step(map, limited, {10, 0, 10}, INT32_MIN, INT32_MAX) &&
            !ground_step(map, limited, {10, 0, 10}, 0, 0) &&
            !ground_step(map, limited, {INT32_MIN, 0, 0}, -1, 0), "limit any caller-provided offset");
    require(ground_step(map, limited, {10, 0, 10}, 0, 1).has_value(), "one cardinal step remains valid");
}
} // namespace
