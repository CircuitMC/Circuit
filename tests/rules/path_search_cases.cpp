// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/path_search.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <algorithm>
#include <map>
#include <tuple>

namespace {
using namespace circuit::gameplay::detail;
using circuit::contracts::BlockPos;
using circuit::test::require;

constexpr PathCell stone{PathMatter::solid, PathMatter::solid, PathMatter::clear, 16};
constexpr PathCell shape(int top) {
    return top >= low_shape ? PathCell{PathMatter::solid, PathMatter::solid, PathMatter::clear, static_cast<std::uint8_t>(top)} :
                              PathCell{PathMatter::clear, PathMatter::clear, PathMatter::clear, static_cast<std::uint8_t>(top)};
}
constexpr PathCell matter(PathMatter m) { return {m, PathMatter::clear, m, 0}; }

// A floor below y = 0 in a corridor along x, three wide, with cells put into it.
struct Course {
    std::map<std::tuple<int, int, int>, PathCell> put{};
    int half{1};
    void set(int x, int y, int z, PathCell c) { put[{x, y, z}] = c; }
    void across(int x, int y, PathCell c) {
        for (int z = -half; z <= half; ++z) set(x, y, z, c);
    }
    [[nodiscard]] PathCells cells() const {
        return [this](BlockPos p) -> PathCell {
            if (const auto it = put.find({p.x, p.y, p.z}); it != put.end()) return it->second;
            if (std::abs(p.z) > half || p.x < 0 || p.x > 8) return {PathMatter::tall, PathMatter::clear, PathMatter::clear, 16};
            return p.y < 0 ? stone : PathCell{};
        };
    }
};
PathBody walker() {
    PathBody b;
    b.cost = usual_costs();
    b.near = usual_margins();
    return b;
}
Way walk(const Course& c, const PathBody& b, BlockPos goal = {8, 0, 0}) { return find_way(c.cells(), b, {0, 0, 0}, goal); }

CIRCUIT_TEST("a way climbs shapes of up to a block and a half and passes under none that are too low") {
    for (const int top : {1, 7, 8, 14, 15, 16}) {
        Course c;
        c.across(4, 0, shape(top));
        const auto way = walk(c, walker());
        require(way.end == WayEnd::reached, "a shape of up to a block is no obstacle");
        const bool over = std::ranges::contains(way.cells, 1, &BlockPos::y);
        require(over == (top >= low_shape), "half a block and more lifts the cell it stands in");
    }
    Course high;
    high.across(4, 0, stone);
    high.across(4, 1, shape(4));
    require(walk(high, walker()).end == WayEnd::reached, "a quarter above a block");
    high.across(4, 1, shape(8));
    require(walk(high, walker()).end == WayEnd::blocked, "a block and a half");
    Course fence;
    fence.across(4, 0, {PathMatter::tall, PathMatter::clear, PathMatter::clear, 16});
    require(walk(fence, walker()).end == WayEnd::blocked, "nothing climbs a fence");
    Course roof;
    roof.across(4, 1, stone);
    require(walk(roof, walker()).end == WayEnd::blocked, "a tall body does not fit");
    auto low = walker();
    low.tall = 1;
    require(walk(roof, low).end == WayEnd::reached, "a low one does");
    Course lintel;
    lintel.across(4, 0, stone);
    lintel.across(3, 2, stone);
    require(walk(lintel, walker()).end == WayEnd::blocked, "no jump under a ceiling");
}

CIRCUIT_TEST("a carpet adds to a floor but does not bridge a gap") {
    Course c;
    c.across(4, 0, shape(1));
    require(walk(c, walker()).end == WayEnd::reached, "on a solid floor");
    for (int y = -1; y >= -7; --y) c.across(4, y, {});
    require(walk(c, walker()).end == WayEnd::blocked, "nav_shapes gap_1_carpet");
    auto bee = walker();
    bee.flies = true;
    require(walk(c, bee).end == WayEnd::reached, "a flier still crosses");
}

CIRCUIT_TEST("a way goes down as deep as its body allows") {
    for (const int depth : {1, 3, 4}) {
        Course c;
        for (int x = 4; x <= 8; ++x)
            for (int y = -depth; y < 0; ++y) c.across(x, y, {});
        const BlockPos goal{8, -depth, 0};
        require((walk(c, walker(), goal).end == WayEnd::reached) == (depth <= 3), "three cells and no more");
        auto brave = walker();
        brave.drop = 5;
        require(walk(c, brave, goal).end == WayEnd::reached, "five for a goat");
    }
}

CIRCUIT_TEST("a wide body needs all of its cells, and none cuts a corner") {
    Course gap;
    gap.set(4, 0, -1, {PathMatter::tall, PathMatter::clear, PathMatter::clear, 16});
    gap.set(4, 0, 1, {PathMatter::tall, PathMatter::clear, PathMatter::clear, 16});
    require(walk(gap, walker()).end == WayEnd::reached, "one cell of room");
    auto wide = walker();
    wide.wide = 2;
    require(walk(gap, wide).end != WayEnd::reached, "not for two");
    Course corner;
    corner.half = 0;
    auto c = corner.cells();
    const PathCells diagonal = [](BlockPos p) -> PathCell {
        if (p.y < 0) return stone;
        return p.x == p.z ? PathCell{} : PathCell{PathMatter::tall, PathMatter::clear, PathMatter::clear, 16};
    };
    require(find_way(diagonal, walker(), {0, 0, 0}, {2, 0, 2}).cells.size() == 1, "between two walls");
}

CIRCUIT_TEST("a way goes around what costs more than the detour") {
    // The straight cell is honey; the lanes beside it are free.
    Course c;
    c.set(4, 0, 0, matter(PathMatter::honey));
    const auto way = walk(c, walker());
    require(way.end == WayEnd::reached && !std::ranges::contains(way.cells, BlockPos{4, 0, 0}), "around honey");
    c.across(4, 0, matter(PathMatter::honey));
    require(walk(c, walker()).end == WayEnd::reached, "through it where there is no other way");
    c.across(4, 0, matter(PathMatter::lava));
    require(walk(c, walker()).end == WayEnd::blocked, "never through lava");
}

CIRCUIT_TEST("a way ends at the nearest cell, at its length limit and at blocks that are not loaded") {
    Course c;
    c.across(5, 0, {PathMatter::tall, PathMatter::clear, PathMatter::clear, 16});
    auto way = walk(c, walker());
    require(way.end == WayEnd::blocked && way.cells.back() == BlockPos{4, 0, 0}, "as near as it gets");
    auto tired = walker();
    tired.travel = 6;
    way = walk({}, tired);
    require(way.end == WayEnd::blocked && way.cells.back() == BlockPos{5, 0, 0}, "shorter than its range");
    c.across(5, 0, {PathMatter::unloaded, PathMatter::unloaded, PathMatter::unloaded, 0});
    require(walk(c, walker()).end == WayEnd::incomplete, "unknown is not blocked");
    require(walk(c, walker()).cells == walk(c, walker()).cells, "the same way every time");
}

CIRCUIT_TEST("only some open doors, and bodies in water keep to its surface or dive") {
    Course c;
    c.across(4, 0, {PathMatter::wooden_door, PathMatter::clear, PathMatter::clear, 16});
    require(walk(c, walker()).end == WayEnd::blocked, "closed to most");
    auto hand = walker();
    hand.opens_doors = true;
    require(walk(c, hand).end == WayEnd::reached, "opened by hand");
    Course pool;
    for (int x = 3; x <= 6; ++x)
        for (int y = -2; y < 0; ++y) pool.across(x, y, matter(PathMatter::water));
    auto floats = walker();
    floats.floats = true;
    require(walk(pool, floats).end == WayEnd::reached, "across the surface");
    auto dives = walker();
    dives.dives = true;
    dives.cost[static_cast<std::size_t>(PathMatter::water)] = 0;
    require(walk(pool, dives, {5, -2, 0}).cells.back() == BlockPos{5, -2, 0}, "down to the bottom");
    // Level first, then down slantwise, as recorded drowned swim.
    const auto slant = walk(pool, dives, {6, -2, 0});
    require(slant.end == WayEnd::reached && slant.cells.back() == BlockPos{6, -2, 0}, "slantwise through water");
    // A flier needs no floor and rises over a wall, or goes through its hole.
    for (const bool hole : {false, true}) {
        Course wall;
        for (int y = 0; y < 4; ++y)
            if (!hole || y != 2) wall.across(4, y, matter(PathMatter::solid));
        auto flies = walker();
        flies.tall = 1;
        flies.flies = true;
        flies.cost[static_cast<std::size_t>(PathMatter::water)] = -1;
        const auto way = walk(wall, flies);
        int top = 0;
        for (const auto& c : way.cells) top = std::max(top, c.y);
        require(way.end == WayEnd::reached && top == (hole ? 2 : 4), hole ? "through the hole" : "over the wall");
        wall.across(4, 2, matter(PathMatter::water));
        for (int y = 4; y < 20; ++y) wall.across(4, y, matter(PathMatter::water));
        require(walk(wall, flies).end != WayEnd::reached, "never into water");
    }
    // Recorded husks fell through water without a bottom, out of the world.
    Course shaft;
    for (int x = 4; x <= 8; ++x) {
        for (int y = -9; y < -3; ++y) shaft.across(x, y, {});
        shaft.across(x, -3, matter(PathMatter::water));
        for (int y = -2; y < 0; ++y) shaft.across(x, y, {});
    }
    auto sinks = walker();
    sinks.floats = false;
    require(walk(shaft, sinks, {8, -2, 0}).cells.back() == BlockPos{4, -3, 0}, "water ends the drop of what sinks in it");
    sinks.drop = sinks.water_drop = 2;
    require(walk(shaft, sinks, {8, -2, 0}).cells.size() == 4, "but not below its limit");
}

CIRCUIT_TEST("cells tell what recorded creatures make of a block") {
    using circuit::test::registry_block;
    using enum PathMatter;
    for (const char* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **circuit::contracts::BundleRegistry::select_for_replay(version, circuit::contracts::portal_rules);
        const auto cell = [&](std::string_view name, std::vector<circuit::gameplay::registry::Property> props = {}) {
            return path_cell(registry_block(name, std::move(props)), bundle);
        };
        require(cell("air") == PathCell{} && cell("dirt") == stone, "nothing and a full cube");
        require(cell("oak_slab", {{"type", "bottom"}}) == PathCell{solid, solid, clear, 8}, "half a block is stood on");
        require(cell("white_carpet") == PathCell{clear, clear, clear, 1}, "a carpet is walked over in its cell");
        require(cell("oak_fence").inside == tall && cell("cobblestone_wall").inside == tall, "fences and walls");
        require(cell("oak_fence_gate").inside == tall && cell("oak_fence_gate", {{"open", "true"}}).inside == clear, "gates by state");
        require(cell("oak_door").inside == wooden_door && cell("iron_door").inside == iron_door &&
                cell("oak_door", {{"open", "true"}}).inside == clear, "doors by state");
        require(cell("water").inside == water && cell("lava").inside == lava && cell("magma_block").above == fire, "liquids and heat");
        require(cell("cactus").near == thorns && cell("honey_block").inside == honey && cell("rail").inside == rail, "others to avoid");
        // A state with a rule of its own answers like its registry state.
        require(path_cell(circuit::gameplay::blocks::stone(), bundle) == stone, "a modeled block");
    }
}
} // namespace
