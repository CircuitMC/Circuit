// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/version.hpp>
#include <algorithm>
#include <format>
#include <iterator>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace circuit::test;

// Isolate the vertical motion of e1 from boat_motion in a still pool.
// The initial fall, reversal and final drift agree on both versions.
void check_buoyancy(const char* id) {
    circuit::oracle::Oracle world(**BundleRegistry::select_for_simulation(id), 7);
    Admissions admit;
    world.advance(admit({ticket(1, {}, 1), SetGameRule{"randomTickSpeed", 0}}));
    std::vector<CommandBody> pool;
    for (int x = 0; x < 7; ++x)
        for (int z = 0; z < 7; ++z) {
            pool.push_back(place({x, 0, z}, blocks::stone()));
            const bool edge = x == 0 || z == 0 || x == 6 || z == 6;
            pool.push_back(place({x, 1, z}, edge ? blocks::stone() : blocks::water_source()));
        }
    pool.push_back(SummonEntity{"minecraft:oak_boat", {3.5, 2.0, 3.5}, {}, 80, 0});
    world.advance(admit(std::move(pool)));
    const auto sample = [&](Tick t, double height, double speed) {
        while (world.time() < t) world.advance({});
        const auto state = world.dump();
        const auto& boats = state.overworld().entities;
        require(boats.size() == 1 && boats.front().kind == EntityKind::boat, "one boat afloat");
        require(boats.front().position.y == height,
                std::format("tick {} boat height {}, expected {}", t, boats.front().position.y, height));
        require(boats.front().velocity.y == speed,
                std::format("tick {} boat vertical velocity {}, expected {}", t, boats.front().velocity.y, speed));
    };
    sample(7, 1.532624307997523, -0.0025403644571704454);
    sample(16, 1.5204465116793866, 1.2671061128816281e-4);
    sample(110, 1.5232638322213845, 7.785667527349105e-10);
}

CIRCUIT_TEST("boat buoyancy retains the exact vertical speed on 1.21.4") { check_buoyancy("java-1.21.4"); }
CIRCUIT_TEST("boat buoyancy retains the exact vertical speed on 1.21.8") { check_buoyancy("java-1.21.8"); }

BlockState tank_block(const VersionBundle& bundle, std::string_view name, std::vector<registry::Property> props = {}) {
    const auto block = registry::find_block(bundle.schema.content_release, name).value();
    return BlockState::registered(registry::state_of(block, props).value());
}

// The two official servers agree on the motion in these covered tanks.
// Opposing currents expose the order of contacts down to the last bit.
void check_submerged_columns(const char* id) {
    const auto& bundle = **BundleRegistry::select_for_simulation(id);
    circuit::oracle::Oracle world(bundle, 0);
    Admissions admit;
    world.advance(admit({ticket(1, {}, 1), SetGameRule{"randomTickSpeed", 0}}));
    const auto up = tank_block(bundle, "bubble_column", {{"drag", "false"}});
    const auto down = tank_block(bundle, "bubble_column", {{"drag", "true"}});
    const auto soul_sand = tank_block(bundle, "soul_sand");
    const auto magma = tank_block(bundle, "magma_block");
    enum class Column { rise, sink, single_rise, single_sink, opposite_x, opposite_z, water };
    using enum Column;
    struct Sample {
        Column column;
        const char* type;
        double height, speed, first, final_height, final_speed;
    };
    constexpr Sample samples[]{
        {rise, "minecraft:oak_boat", 2, 0, 0.7, 6.4375, 0.7},
        {sink, "minecraft:spruce_boat", 4, 0, -0.3, 1, -0.3},
        {single_rise, "minecraft:bamboo_raft", 2, 0, 0.21046153845122226, 6.4375, 0.12},
        {single_sink, "minecraft:oak_boat", 4, 0, -0.14953846154877773, 1, -0.06},
        {opposite_x, "minecraft:spruce_boat", 2, 0, -0.029538461548777734, 1, 0},
        {opposite_z, "minecraft:spruce_boat", 2.5, 0.4, 0.2704615384512219, 1, 0},
        {water, "minecraft:bamboo_raft", 2, 0, -0.02953846154877773, 1, 0},
    };
    std::vector<CommandBody> pool;
    for (std::size_t i = 0; i < std::size(samples); ++i) {
        const auto [column, type, height, speed, first, final_height, final_speed] = samples[i];
        const int cx = 2 + 4 * static_cast<int>(i % 4), cz = 2 + 4 * static_cast<int>(i / 4);
        for (int x = -2; x <= 2; ++x)
            for (int z = -2; z <= 2; ++z) {
                const bool edge = x == -2 || x == 2 || z == -2 || z == 2;
                const bool single = column == single_rise || column == single_sink;
                const bool bubble = !edge && column != water && (!single || (x == 0 && z == 0));
                const bool rising = column == rise || column == single_rise ||
                                    (column == opposite_x && x == 0) || (column == opposite_z && z == -1);
                pool.push_back(place({cx + x, 0, cz + z}, bubble ? (rising ? soul_sand : magma) : blocks::obsidian()));
                const auto fluid = bubble ? (rising ? up : down) : blocks::water_source();
                for (int y = 1; y <= 6; ++y)
                    pool.push_back(place({cx + x, y, cz + z}, edge ? blocks::obsidian() : fluid));
                if (!edge) pool.push_back(place({cx + x, 7, cz + z}, blocks::glass()));
            }
        pool.push_back(SummonEntity{type, {cx + 0.5, height, cz + 0.5}, {0, speed, 0}});
    }
    world.advance(admit(std::move(pool)));
    const auto start = world.dump();
    while (world.time() < 5) world.advance({});
    const auto mixed = world.dump();
    require(mixed.overworld().entities.at(4).velocity.y == -0.0807692307974391 &&
            mixed.overworld().entities.at(5).velocity.y == 0.04579326920256044, "mixed columns apply in contact order");
    while (world.time() < 92) world.advance({});
    const auto end = world.dump();
    require(start.overworld().entities.size() == std::size(samples) && end.overworld().entities.size() == std::size(samples),
            "one boat in each covered tank");
    for (std::size_t i = 0; i < std::size(samples); ++i) {
        const auto& s = samples[i];
        const auto& first = start.overworld().entities[i];
        const auto& last = end.overworld().entities[i];
        require(first.velocity.y == s.first, std::format("tank {} initial speed {}, expected {}", i, first.velocity.y, s.first));
        require(last.position.y == s.final_height && last.velocity.y == s.final_speed && last.on_ground == (s.final_height == 1),
                std::format("tank {} after contact with the lid or floor", i));
    }
}

CIRCUIT_TEST("submerged boat and raft bubble contacts on 1.21.4") { check_submerged_columns("java-1.21.4"); }
CIRCUIT_TEST("submerged boat and raft bubble contacts on 1.21.8") { check_submerged_columns("java-1.21.8"); }

// Both official servers. The first two moves cross a single column without
// touching it at either endpoint. The diagonal can also cross a column
// between the two horizontal segments, as well as on the direct path.
void check_fast_columns(const char* id, bool newer) {
    const auto& bundle = **BundleRegistry::select_for_simulation(id);
    circuit::oracle::Oracle world(bundle, 0);
    Admissions admit;
    world.advance(admit({ticket(1, {1, 1}, 2), SetGameRule{"randomTickSpeed", 0}}));
    const auto up = tank_block(bundle, "bubble_column", {{"drag", "false"}});
    const auto down = tank_block(bundle, "bubble_column", {{"drag", "true"}});
    const auto sand = tank_block(bundle, "soul_sand"), magma = tank_block(bundle, "magma_block");
    std::vector<CommandBody> pool;
    for (int x = 0; x <= 36; ++x)
        for (int z = 0; z <= 24; ++z) {
            const bool wall = x == 0 || x == 36 || z == 0 || z == 24;
            const bool rise = (x == 5 && z == 3) || (x == 29 && z == 5) || ((x == 17 || x == 29) && z == 17);
            const bool sink = (x == 17 && z == 3) || ((x == 5 || x == 30) && z == 17);
            pool.push_back(place({x, 0, z}, rise ? sand : sink ? magma : blocks::obsidian()));
            for (int y = 1; y < 12; ++y)
                pool.push_back(place({x, y, z}, wall ? blocks::obsidian() : rise ? up : sink ? down : blocks::water_source()));
            pool.push_back(place({x, 12, z}, blocks::glass()));
        }
    struct Sample {
        Vec3 start, initial, end, velocity;
    };
    const Sample cases[]{
        {{3.5, 2.3, 3.5}, {9.9, 0, 0}, {7.954999881982803, 2.270461538451222, 3.5}, {4.454999881982803, 0.09046153845122226, 0}},
        {{20.5, 2.3, 3.5}, {-9.9, 0, 0}, {16.045000118017196, 2.270461538451222, 3.5}, {-4.454999881982803, -0.08953846154877773, 0}},
        {{27.5, 2.3, 3.5}, {9.9, 0, 9.9}, {31.954999881982804, 2.270461538451222, 7.954999881982803},
         {4.454999881982803, newer ? 0.030461538451222268 : 0.09046153845122226, 4.454999881982803}},
        {{5.5, 1.3, 17.5}, {0, 9.9, 0}, {5.5, 8.695461538451225, 17.5}, {0, 6.91546153845122, 0}},
        {{17.5, 10.3, 17.5}, {0, -9.9, 0}, {17.5, 2.8454615384512234, 17.5}, {0, -6.374538461548784, 0}},
        {{27.5, 9.3, 15.5}, {9.9, -9.9, 9.9}, {31.954999881982804, 1.8454615384512234, 19.954999881982804},
         {4.454999881982803, newer ? -0.24000000000000002 : -0.060000000000000026, 4.454999881982803}},
    };
    for (const auto& c : cases) pool.push_back(SummonEntity{"minecraft:oak_boat", c.start, c.initial});
    world.advance(admit(std::move(pool)));
    const auto after = world.dump();
    const auto& boats = after.overworld().entities;
    require(boats.size() == std::size(cases), "one boat per crossing");
    for (std::size_t i = 0; i < std::size(cases); ++i) {
        const auto& e = boats[i];
        require(e.position == cases[i].end && e.velocity == cases[i].velocity && !e.on_ground,
                std::format("crossing {} at ({},{},{}) moving ({},{},{})", i, e.position.x, e.position.y, e.position.z,
                            e.velocity.x, e.velocity.y, e.velocity.z));
    }
}

CIRCUIT_TEST("fast boats cross sparse submerged columns on 1.21.4") { check_fast_columns("java-1.21.4", false); }
CIRCUIT_TEST("fast boats cross sparse submerged columns on 1.21.8") { check_fast_columns("java-1.21.8", true); }

// The observed squared step lengths straddle the threshold by about
// 1e-13. The same setup in another level must use that level's columns.
void check_column_threshold(const char* id, bool newer) {
    const auto& bundle = **BundleRegistry::select_for_simulation(id);
    circuit::oracle::Oracle world(bundle, 0);
    Admissions admit;
    const auto level = [](std::size_t) { return DimensionId::the_end; };
    world.advance(admit({ticket(1, {1, 0}, 1)}, level));
    const auto up = tank_block(bundle, "bubble_column", {{"drag", "false"}});
    const auto sand = tank_block(bundle, "soul_sand");
    std::vector<CommandBody> pool;
    for (int x = 12; x <= 21; ++x)
        for (int z = 4; z <= 8; ++z) {
            const bool wall = x == 12 || x == 21 || z == 4 || z == 8;
            const bool rise = z == 6 && (x == 15 || x == 18);
            pool.push_back(place({x, 0, z}, rise ? sand : blocks::obsidian()));
            for (int y = 1; y < 6; ++y)
                pool.push_back(place({x, y, z}, wall ? blocks::obsidian() : rise ? up : blocks::water_source()));
            pool.push_back(place({x, 6, z}, blocks::glass()));
        }
    pool.push_back(SummonEntity{"minecraft:oak_boat", {15.1, 4.3, 6.5}, {-2.2220889135737085, 0.052717948731703636, 0}});
    pool.push_back(SummonEntity{"minecraft:oak_boat", {18.1, 4.3, 6.5}, {-2.222088913573486, 0.052717948731703636, 0}});
    world.advance(admit(std::move(pool), level));
    const auto first = world.dump();
    const auto& boats = first.level(DimensionId::the_end).entities;
    require(boats.size() == 2, "both boats in the End");
    require(boats[0].position == Vec3{14.100060015381194, 4.31, 6.5} &&
            boats[0].velocity == Vec3{-0.9999399846188047, 0.13, 0}, "just above the threshold");
    require(boats[1].position == Vec3{17.100060015381295, 4.31, 6.5} &&
            boats[1].velocity == Vec3{-0.9999399846187046, newer ? 0.06999999999999999 : 0.009999999999999998, 0},
            "just below the threshold");
    world.advance({});
    const auto next = world.dump();
    const auto& second = next.level(DimensionId::the_end).entities.at(1);
    require(second.position == Vec3{16.65008703422309, newer ? 4.3329615384512215 : 4.2879615384512215, 6.5} &&
            second.velocity == Vec3{-0.44997298115820356, newer ? 0.14296153845122228 : 0.09796153845122227, 0},
            "the release-specific impulse carries into the next move");
}

CIRCUIT_TEST("fast boats near the bubble crossing threshold on 1.21.4") { check_column_threshold("java-1.21.4", false); }
CIRCUIT_TEST("fast boats near the bubble crossing threshold on 1.21.8") { check_column_threshold("java-1.21.8", true); }

// Compare a supported column, interrupted support, and an unsupported
// column next to source water on the two observed block tick boundaries.
void check_column_updates(const char* id) {
    const auto& bundle = **BundleRegistry::select_for_simulation(id);
    circuit::oracle::Oracle world(bundle, 0);
    Admissions admit;
    world.advance(admit({ticket(1, {}, 1), SetGameRule{"randomTickSpeed", 0}}));
    const auto up = tank_block(bundle, "bubble_column", {{"drag", "false"}});
    const auto down = tank_block(bundle, "bubble_column", {{"drag", "true"}});
    const auto soul = tank_block(bundle, "soul_sand");
    const auto magma = tank_block(bundle, "magma_block");
    const auto water = blocks::water_source();
    const auto stone = blocks::obsidian();
    std::vector<CommandBody> tank;
    for (int x = 0; x <= 12; ++x)
        for (int z = 0; z <= 4; ++z) {
            const bool wall = x % 4 == 0 || z == 0 || z == 4;
            const bool center = x % 4 == 2 && z == 2;
            const auto base = x == 2 ? soul : x == 6 ? magma : stone;
            tank.push_back(place({x, 0, z}, center ? base : stone));
            const auto column = x == 6 ? down : up;
            for (int y = 1; y <= 3; ++y)
                tank.push_back(place({x, y, z}, wall ? stone : center ? column : water));
        }
    world.advance(admit(std::move(tank)));
    const auto check = [&](Tick t, BlockState a, BlockState b, BlockState c) {
        while (world.time() < t) world.advance({});
        const auto dump = world.dump();
        for (int y = 1; y <= 3; ++y)
            require(state_at(dump, {2, y, 2}) == a && state_at(dump, {6, y, 2}) == b && state_at(dump, {10, y, 2}) == c,
                    std::format("column states at tick {}, layer {}", t, y));
    };
    // The command phase precedes the level clock increment.
    check(5, up, down, up);
    check(6, up, down, water);
    check(22, up, down, water);
    world.advance(admit({place({2, 0, 2}, stone), place({6, 0, 2}, soul), place({10, 0, 2}, magma)}));
    const auto pending = world.dump();
    for (int x : {2, 6})
        require(std::ranges::count_if(pending.overworld().ticks, [x](const auto& row) {
            return row.list == TickList::block && row.tick.pos == BlockPos{x, 1, 2} && row.tick.due == 27;
        }) == 1, "one support check remains pending when the base changes");
    check(26, up, down, water);
    check(27, water, up, water);
    check(41, water, up, water);
    check(42, water, up, down);
    world.advance(admit({place({10, 0, 2}, stone)}));
    world.advance(admit({place({10, 0, 2}, magma)}));
    check(48, water, up, down);
}

CIRCUIT_TEST("bubble columns follow support and adjacent source water on 1.21.4") { check_column_updates("java-1.21.4"); }
CIRCUIT_TEST("bubble columns follow support and adjacent source water on 1.21.8") { check_column_updates("java-1.21.8"); }
} // namespace
