// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/runtime/world_store.hpp"
#include "../oracle/oracle.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace circuit::test;
using circuit::runtime::detail::ColumnStore;
using circuit::oracle::Oracle;

const VersionBundle& version(std::string_view id) { return **BundleRegistry::select_for_simulation(id); }

constexpr ChunkLevels active{31, 31};
constexpr auto no_cursor = [] {};
constexpr auto missing = BlockState::unloaded_sentinel();

BlockState read(const ColumnStore& store, BlockPos p) {
    const auto view = store.section(p);
    return view ? view->at(section_local_index(p)) : missing;
}

template <class F>
void reject(F operation) {
    try {
        operation();
    } catch (const std::logic_error&) {
        return;
    }
    require(false, "invalid column operation succeeded");
}

void round_trip(const VersionBundle& bundle, const WorldDump& expected, bool reverse) {
    auto actual = expected;
    for (auto& level : actual.levels) {
        if (reverse) {
            std::ranges::reverse(level.chunks);
            std::ranges::reverse(level.blocks);
            std::ranges::reverse(level.block_entities);
            std::ranges::reverse(level.ticks);
            std::ranges::reverse(level.entities);
            std::ranges::reverse(level.turn_offs);
        }
        const ColumnStore store(bundle.shape(level.dimension), level);
        // Do not let a missing column output survive in the destination.
        level.chunks.clear();
        level.blocks.clear();
        level.block_entities.clear();
        level.entities.clear();
        level.ticks.clear();
        level.turn_offs.clear();
        store.append_to(level, expected.time);
    }
    canonicalize(actual);
    require(actual == expected, first_difference(actual, expected));
    require(digest(actual) == digest(expected), "canonical digest agrees");
}

CIRCUIT_TEST("fresh flat columns share immutable sections until the first unequal write") {
    ColumnStore store({-64, 384});
    const std::vector<std::pair<std::int32_t, BlockState>> rows{
        {-64, blocks::stone()}, {-63, blocks::glass()}, {-48, blocks::stone()}, {16, blocks::wheat()}};
    store.set_flat_terrain(rows);
    const BlockPos a{-1, -64, 2}, b{0, -64, 2}, high{-1, -48, 2}, other{0, -48, 2};
    const auto left = chunk_of(a), right = chunk_of(b);
    store.set_levels(left, active, 1, no_cursor);
    store.set_levels(right, active, 1, no_cursor);
    const auto base = store.section(a).value();
    require(base.words && base.words == store.section(b)->words && base.palette == store.section(b)->palette,
            "the floor uses the same immutable storage on both sides");
    int drops = 0;
    const auto drop = [&] { ++drops; };
    store.write(a, blocks::stone(), drop);
    store.write({-1, -62, 2}, blocks::cave_air(), drop);
    require(!drops && store.section(a)->words == base.words, "writing the existing value does not copy");
    store.write(a, blocks::glass(), drop);
    require(drops == 1 && store.section(a)->words != base.words && store.section(b)->words == base.words,
            "drop the cursor even when the palette already has the replacement");
    require(read(store, a) == blocks::glass() && read(store, b) == blocks::stone(), "only one column changed");
    require(store.section(high)->words == store.section(other)->words, "unrelated sections remain shared");
    store.write(a, blocks::air(), drop);
    store.write({-2, -64, 2}, blocks::obsidian(), drop);
    store.write({-3, -64, 2}, blocks::redstone_block(), drop);
    require(read(store, {-2, -64, 2}) == blocks::obsidian() && read(store, {1, -64, 2}) == blocks::stone(),
            "private palette growth leaves the template intact");
    store.set_levels(left, {}, 2, no_cursor);
    require(read(store, a) == missing && read(store, b) == blocks::stone(), "the saved side has no borrowed view");
    store.set_levels(left, active, 5, no_cursor);
    require(read(store, a) == blocks::air() && store.section(high)->words == store.section(other)->words,
            "unload and resume preserve the override and shared rows");
    require(store.ticks_randomly({-1, 16, 2}) && store.ticks_randomly({0, 16, 2}), "shared tick counters");
    for (int x = -16; x < 0; ++x)
        for (int z = 0; z < 16; ++z) store.write({x, 16, z}, blocks::air(), no_cursor);
    require(!store.ticks_randomly({-1, 16, 2}) && store.ticks_randomly({0, 16, 2}), "private tick counters");
    LevelDump out;
    store.append_to(out, 5);
    require(out.blocks.size() == 7 * 256 - 1, "a fully erased section shadows all of its generated cells");
    ColumnStore restored({-64, 384}, out);
    restored.set_flat_terrain(rows);
    restored.set_levels({1, 0}, active, 6, no_cursor);
    require(read(restored, a) == blocks::air() && read(restored, {-1, 16, 2}) == blocks::air() &&
            read(restored, {16, 16, 2}) == blocks::wheat(), "restore does not populate holes or omitted sections");
    const BlockPos fresh{16, -64, 2};
    require(restored.section(b)->words == restored.section(fresh)->words,
            "a restored exact match uses the template again");
    restored.write(b, blocks::air(), no_cursor);
    require(read(restored, b) == blocks::air() && read(restored, fresh) == blocks::stone(),
            "a restored column detaches without modifying its neighbour");
    LevelDump saved;
    restored.append_to(saved, 6);
    std::ranges::reverse(saved.blocks);
    ColumnStore again({-64, 384}, saved);
    again.set_flat_terrain(rows);
    require(read(again, b) == blocks::air() &&
            again.section(b)->words != again.section(fresh)->words &&
            again.section(other)->words == again.section({16, -48, 2})->words,
            "check the entire section and share only identical sections after a second reopen");
    again.set_levels({2, 0}, active, 7, no_cursor);
    require(again.section(fresh)->words == again.section({32, -64, 2})->words,
            "reverse block order still restores the same two-state terrain");
}

CIRCUIT_TEST("common layers include air gaps and require every column to share the template") {
    const std::vector<std::pair<std::int32_t, BlockState>> rows{{-62, blocks::stone()}, {-60, blocks::glass()}};
    const std::array area{ChunkPos{-1, 0}, ChunkPos{0, 0}};
    ColumnStore store({-64, 384});
    store.set_flat_terrain(rows);
    store.set_levels(area[0], active, 1, no_cursor);
    require(store.common_layers(area).empty(), "missing neighbour");
    store.set_levels(area[1], active, 1, no_cursor);
    const std::array expected{blocks::air(), blocks::air(), blocks::stone(), blocks::air(), blocks::glass()};
    require(std::ranges::equal(store.common_layers(area), expected), "from world bottom to top");
    store.write({0, -61, 0}, blocks::water_source(), no_cursor);
    require(store.common_layers(area).empty(), "a private section invalidates the shortcut");
    require(std::ranges::equal(store.common_layers(std::span(area).first(1)), expected), "unmodified neighbour");

    ColumnStore decorated({-64, 384});
    const std::array tree{std::pair{BlockPos{0, -59, 0}, blocks::stone()}};
    decorated.set_flat_terrain(rows, tree);
    for (auto pos : area) decorated.set_levels(pos, active, 1, no_cursor);
    require(decorated.common_layers(area).empty(), "decoration breaks horizontal uniformity");
}

CIRCUIT_TEST("random ticks skip empty sections and see new growth above a private override") {
    ColumnStore store({-64, 384});
    const std::vector<std::pair<std::int32_t, BlockState>> rows{{0, blocks::wheat()}, {64, blocks::wheat()}};
    store.set_flat_terrain(rows);
    store.set_levels({}, active, 1, no_cursor);
    require(store.next_random_section({}, 0) == 4 && store.next_random_section({}, 5) == 8, "shared rows");
    for (int x = 0; x < 16; ++x)
        for (int z = 0; z < 16; ++z) store.write({x, 0, z}, blocks::air(), no_cursor);
    require(store.next_random_section({}, 0) == 8, "removed row stays hidden");
    store.write({0, 80, 0}, blocks::wheat(), no_cursor);
    require(store.next_random_section({}, 9) == 9 && store.next_random_section({}, 10) == 24, "new upper section");
    store.set_levels({}, {}, 2, no_cursor);
    require(store.next_random_section({}, 0) == 24, "unloaded sections are hidden");
}

CIRCUIT_TEST("flat section templates reject bad rows without publishing a partial surface") {
    ColumnStore store({-64, 384});
    using Rows = std::vector<std::pair<std::int32_t, BlockState>>;
    for (const auto& bad : {Rows{{-65, blocks::stone()}}, Rows{{320, blocks::glass()}},
                            Rows{{-64, blocks::stone()}, {-64, blocks::glass()}},
                            Rows{{2, blocks::stone()}, {-2, blocks::stone()}},
                            Rows{{0, missing}}, Rows{{0, blocks::air()}}})
        reject([&] { store.set_flat_terrain(bad); });
    const Rows valid{{0, blocks::glass()}};
    store.set_flat_terrain(valid);
    store.set_levels({}, active, 1, no_cursor);
    reject([&] { store.set_flat_terrain(valid); });
    require(read(store, {0, -64, 0}) == blocks::air() && read(store, {0, 0, 0}) == blocks::glass(),
            "invalid definitions leave no cells behind");
}
} // namespace

CIRCUIT_TEST("column index matches the oracle in both insertion orders across versions, dimensions and reloads") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = version(id);
        Oracle oracle(bundle, 7);
        Admissions admit;
        bool blocks_pending = false, fluids_pending = false, saved = false, returning = false;
        for (Tick t = 1; t <= 13; ++t) {
            std::vector<CommandBody> commands;
            std::vector<DimensionId> levels;
            for (const auto d : level_order) {
                const auto key = static_cast<unsigned>(d) + 1;
                const auto& shape = bundle.shape(d);
                if (t == 1 || t == 8) commands.push_back(ticket(key, {-1, 0}, 1));
                if (t == 2) {
                    append(commands, {place({-17, shape.min_y, 0}, blocks::stone()),
                                      place({15, shape.min_y + shape.height - 1, -1}, blocks::glass()),
                                      place({-1, 5, 0}, blocks::chest()), insert({-1, 5, 0}, 0, items::stone, 3),
                                      place({0, 5, 0}, blocks::hopper(Direction::west)),
                                      place({-1, 10, 0}, blocks::water_source()),
                                      place({0, 4, -1}, blocks::stone()),
                                      SpawnItem{at_block(0.5, 5.0, -0.5), {}, {items::stone, 2}},
                                      place({-3, 8, -1}, blocks::lamp()), place({-2, 8, -1}, blocks::lever(true))});
                }
                if (t == 3) commands.push_back(use_lever({-2, 8, -1}));
                if (t == 4) commands.push_back(RemoveTicket{key});
                levels.resize(commands.size(), d);
            }
            oracle.advance(admit(std::move(commands), [&](auto i) { return levels[i]; }));
            const auto state = oracle.dump();
            require(state.levels.size() == 3, "all dimensions reached");
            for (const auto& l : state.levels) {
                if (t == 2) {
                    require(l.block_entities.size() >= 2 && !l.entities.empty(), "containers and a loose item");
                    require(state_at(state, {-17, bundle.shape(l.dimension).min_y, 0}, l.dimension) == blocks::stone(), "bottom");
                }
                for (const auto& pending : l.ticks) {
                    blocks_pending |= pending.list == TickList::block;
                    fluids_pending |= pending.list == TickList::fluid;
                }
                for (const auto& e : l.entities) {
                    saved |= t == 4 && e.returns == 0;
                    returning |= t == 8 && e.returns == 9;
                }
            }
            round_trip(bundle, state, false);
            round_trip(bundle, state, true);
        }
        require(blocks_pending, "no block ticks");
        require(fluids_pending, "no fluid ticks");
        require(saved, "no saved item");
        require(returning, "no returning item");
    }
}

CIRCUIT_TEST("column index revisits distant neighborhoods after growth, unload and removal") {
    ColumnStore store({-64, 384});
    ColumnStore light({-64, 384});
    // Each group competes for the same nearby slots, including across zero.
    std::vector<ChunkPos> places;
    for (int i = -40; i < 40; ++i)
        for (int j = -8; j <= 8; ++j) {
            const ChunkPos pos{32 * i, j};
            places.push_back(pos);
            require(!store.record(pos), "not yet created");
            store.set_levels(pos, active, 1, no_cursor);
            light.share(pos, store);
            require(store.generation(pos) && light.generation(pos), "arrival after a miss");
        }
    for (const auto pos : places) {
        const auto* live = store.record(pos);
        const auto* shared = light.record(pos);
        require(live && shared && live->pos == pos && shared->pos == pos, "distinct owners");
        if (pos.z != 0) continue;
        store.set_levels(pos, {}, 2, no_cursor);
        light.forget(pos);
    }
    for (const auto pos : places) {
        if (pos.z == 0) {
            require(store.record(pos) && !store.generation(pos) && !light.record(pos), "saved here, gone from light");
            store.set_levels(pos, active, 3, no_cursor);
            light.share(pos, store);
        }
        require(store.generation(pos) == Generation{pos.z == 0 ? 1u : 0u}, "current lifetime");
        require(light.generation(pos) && light.record(pos)->pos == pos, "light sees the returning column");
    }
}

CIRCUIT_TEST("column index keeps a borrowed section across rehash and drops it before access changes") {
    ColumnStore store({-64, 384});
    constexpr BlockPos p{-17, -64, -1}, other{-18, -64, -1};
    const auto key = chunk_of(p);
    require(read(store, p) == missing, "unknown column");
    store.set_levels(key, active, 1, no_cursor);
    auto cursor = store.section(p);
    require(cursor && cursor->bits == 0, "untouched loaded section is air");
    const auto drop = [&] {
        require(cursor && cursor->at(section_local_index(p)) == read(store, p), "old cursor still valid before invalidation");
        cursor.reset();
    };
    store.write(p, blocks::stone(), drop);
    require(!cursor, "first populated cell");
    cursor = store.section(p);
    for (int i = 0; i < 2048; ++i) store.set_levels({i, -i}, active, 2, no_cursor);
    store.write(other, blocks::stone(), drop);
    require(cursor && cursor->at(section_local_index(other)) == blocks::stone(), "in-place write visible after hash table growth");
    store.write(other, blocks::wheat(), drop);
    require(!cursor && store.ticks_randomly(other), "palette change");
    cursor = store.section(p);
    store.set_levels(key, {31, 32}, 3, drop);
    require(!cursor, "a simulation access change with the same load level invalidates the cursor");
    cursor = store.section(p);
    store.set_levels(key, {31, 32}, 3, drop);
    require(cursor.has_value(), "unchanged access");
    store.set_levels(key, {}, 4, drop);
    require(!cursor && read(store, p) == missing && !store.ticks_randomly(other), "unload hides the column");
    reject([&] { store.write(other, blocks::glass(), drop); });
    store.set_levels(key, active, 7, no_cursor);
    require(read(store, p) == blocks::stone() && store.ticks_randomly(other), "saved column reactivated");
}

CIRCUIT_TEST("column index unload and interrupted return preserve the oracle's remaining delays") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = version(id);
        Oracle oracle(bundle, 7);
        Admissions admit;
        constexpr BlockPos lever{1, 0, 5}, lamp{2, 0, 5};
        oracle.advance(admit({ticket(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0}}));
        oracle.advance(admit({place({4, -1, 4}, blocks::stone()), SpawnItem{{4.5, 0., 4.5}, {}, {items::stone, 3}},
                              place(lamp, blocks::lamp()), place(lever, blocks::lever(true)),
                              place({10, 2, 10}, blocks::water_source())}));
        oracle.advance(admit({use_lever(lever)}));
        const auto start = oracle.dump();
        const auto& initial = start.overworld();
        require(initial.entities.size() == 1 && initial.ticks.size() == 2, "one saved item and both kinds of pending tick");
        ColumnStore store(bundle.world, initial);
        const auto original = store.generation({0, 0});
        for (Tick t = 4; t <= 11; ++t) {
            std::vector<CommandBody> commands;
            if (t == 4) commands.emplace_back(RemoveTicket{1});
            if (t == 8) commands.emplace_back(ticket(2, {0, 0}, 0));
            if (t == 9) commands.emplace_back(RemoveTicket{2});
            if (t == 11) commands.emplace_back(ticket(3, {0, 0}, 0));
            oracle.advance(admit(std::move(commands)));
            const bool loaded = t == 8 || t == 11;
            for (const auto& c : initial.chunks)
                store.set_levels(c.pos, loaded ? ChunkLevels{c.load, c.simulation} : ChunkLevels{}, t, no_cursor);
            const auto expected = oracle.dump();
            WorldDump actual;
            store.append_to(actual.level(DimensionId::overworld), t);
            canonicalize(actual);
            const auto& got = actual.overworld();
            const auto& want = expected.overworld();
            require(got.chunks == want.chunks && got.blocks == want.blocks, "generation and reload timing");
            require(got.entities == want.entities && got.ticks == want.ticks, "delayed entities and remaining tick delays");
            require(store.generation({0, 0}).has_value() == loaded && read(store, lamp).is_unloaded() != loaded, "access follows load");
            if (loaded) require(store.generation({0, 0}) != original, "a handle cannot survive reload");
        }
    }
}

CIRCUIT_TEST("column index rejects invalid owners and exhausted generations before changing state") {
    constexpr WorldShape shape{-64, 384};
    constexpr ChunkPos key{-1, -1};
    constexpr BlockPos p{-1, -1, -1};
    ColumnStore store(shape);
    reject([&] { store.write(p, blocks::stone(), no_cursor); });
    store.set_levels(key, active, 1, no_cursor);
    const auto unexpected = [] { throw std::runtime_error("unexpected cursor drop"); };
    for (const int y : {-65, 320}) {
        const BlockPos outside{-1, y, -1};
        require(!store.section(outside), "no section outside build height");
        reject([&] { store.write(outside, blocks::stone(), unexpected); });
    }
    reject([&] { store.write(p, missing, unexpected); });
    require(read(store, p) == blocks::air(), "invalid writes have no effect");
    LevelDump input;
    input.blocks.emplace_back(p, blocks::stone().raw());
    reject([&] { ColumnStore invalid(shape, input); });
    input.chunks.push_back({key, std::numeric_limits<std::uint32_t>::max(), ChunkLevel::unloaded, unloaded_level, unloaded_level, 2});
    ColumnStore saved(shape, input);
    try {
        saved.set_levels(key, active, 8, unexpected);
        require(false, "generation wrapped");
    } catch (const std::overflow_error&) {}
    LevelDump after;
    saved.append_to(after, 8);
    require(after == input && !saved.generation(key), "the saved column was not changed");
    input.chunks.push_back(input.chunks.front());
    reject([&] { ColumnStore duplicate(shape, input); });
}

CIRCUIT_TEST("column index section growth keeps other heights readable and saves negative positions") {
    constexpr WorldShape shape{-64, 384};
    ColumnStore store(shape);
    const ChunkPos key{-1, -1};
    store.set_levels(key, active, 1, no_cursor);
    const BlockPos top{-1, 319, -1};
    store.write(top, blocks::glass(), no_cursor);
    const auto cursor = store.section(top);
    require(cursor.has_value(), "top section");
    LevelDump expect;
    expect.blocks.emplace_back(top, blocks::glass().raw());
    for (int y = 303; y >= shape.min_y; y -= 16) {
        const BlockPos pos{-1, y, -1};
        store.write(pos, blocks::stone(), no_cursor);
        expect.blocks.emplace_back(pos, blocks::stone().raw());
        require(cursor->at(section_local_index(top)) == blocks::glass(), "unrelated section growth kept the borrowed palette");
    }
    std::ranges::reverse(expect.blocks);
    LevelDump level;
    store.append_to(level, 1);
    require(level.blocks == expect.blocks, "sparse sections with a negative origin");
}

CIRCUIT_TEST("column index partitions ticks, turn-offs and falling entities by horizontal position") {
    const ChunkPos west{-1, 0}, east{0, 0};
    LevelDump initial;
    for (auto key : {west, east}) initial.chunks.push_back({key, 1, ChunkLevel::entity_ticking, 31, 31});
    for (int x : {-1, 0}) {
        const BlockPos p{x, 1, 0};
        Entity entity;
        entity.id = {static_cast<std::uint64_t>(x + 2)};
        entity.position = {x + 0.75, -65, 0.5};
        entity.item().stack = {items::stone, 1};
        initial.entities.push_back(entity);
        initial.turn_offs.emplace_back(p, 1);
        initial.ticks.push_back({TickList::block, {p, blocks::lamp().type(), 12, 0, entity.id.value}});
    }
    ColumnStore store({-64, 384}, initial);
    store.set_levels(west, {}, 4, no_cursor);
    store.set_levels(west, active, 9, no_cursor);
    WorldDump state;
    store.append_to(state.level(DimensionId::overworld), 9);
    canonicalize(state);
    const auto& level = state.overworld();
    require(level.entities.size() == 2 && level.entities[0].returns == 10 && !level.entities[1].returns,
            "the entity below the floor at x=-0.25 belongs to the west");
    require(level.ticks.size() == 2 && level.ticks[0].tick.pos.x == 0 && level.ticks[0].tick.due == 12 &&
                level.ticks[1].tick.pos.x == -1 && level.ticks[1].tick.due == 16,
            "the east tick is untouched and drains before the shifted west tick");
    require(level.turn_offs == initial.turn_offs, "turn-offs stay in their columns");
    std::uint64_t next = 3;
    store.return_entities(version("java-1.21.4"), 10, next, [](EntityId old, const Entity& returned) {
        require(old.value == 1 && returned.id.value == 3 && !returned.returns, "only the west item comes back");
    });
    require(next == 4, "one replacement ID");
    LevelDump later;
    store.append_to(later, 11);
    require(std::ranges::all_of(later.chunks, [](const auto& c) { return c.resumes == 0; }), "expired resume times are omitted");
}

CIRCUIT_TEST("column index retains explicit cave and void air on restore but normalizes rule writes") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = version(id);
        Oracle oracle(bundle, 7);
        Admissions admit;
        oracle.advance(admit({ticket(1, {0, 0}, 0)}));
        auto state = oracle.dump();
        auto& input = state.level(DimensionId::overworld);
        const BlockPos a{0, 0, 0}, b{0, 1, 0};
        input.blocks = {{a, blocks::cave_air().raw()}, {b, blocks::void_air().raw()}};
        const auto restored = Oracle(bundle, 7, state).dump();
        require(restored.overworld().blocks.size() == 2, "explicit air survives oracle restore");
        ColumnStore store(bundle.world, input);
        require(read(store, a) == blocks::cave_air() && read(store, b) == blocks::void_air(), "restore preserves air variants");
        LevelDump output;
        store.append_to(output, state.time);
        require(output.blocks == restored.overworld().blocks, "explicit air in the next dump");
        store.write(a, blocks::void_air(), no_cursor);
        store.write(b, blocks::air(), no_cursor);
        LevelDump cleared;
        store.append_to(cleared, state.time);
        require(cleared.blocks.empty(), "writes normalize every air variant");
    }
}

CIRCUIT_TEST("column index canonicalizes saved load and simulation levels on restore") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = version(id);
        auto input = Oracle(bundle, 7).dump();
        auto& level = input.level(DimensionId::overworld);
        level.chunks.push_back({{0, 0}, 1, ChunkLevel::unloaded, 35, 36, 1});
        const auto restored = Oracle(bundle, 7, input).dump();
        const ColumnStore store(bundle.world, level);
        LevelDump output;
        store.append_to(output, input.time);
        require(output.chunks == restored.overworld().chunks, "saved levels use the unloaded marker");
    }
}

CIRCUIT_TEST("column index returns entities in column and old id order on both versions") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = version(id);
        Oracle oracle(bundle, 7);
        Admissions admit;
        oracle.advance(admit({ticket(1, {0, 0}, 1)}));
        oracle.advance(admit({SpawnItem{{1.5, 8., 0.5}, {}, {items::stone, 1}},
                              SpawnItem{{-0.5, 8., 0.5}, {}, {items::stone, 2}},
                              SpawnItem{{-8.5, 8., 0.5}, {}, {items::stone, 3}}}));
        oracle.advance(admit({RemoveTicket{1}}));
        oracle.advance(admit({ticket(2, {0, 0}, 1)}));
        auto before = oracle.dump();
        auto& level = before.level(DimensionId::overworld);
        require(level.entities.size() == 3, "three returning items");
        std::ranges::reverse(level.chunks);
        std::ranges::reverse(level.entities);
        ColumnStore store(bundle.world, level);
        std::uint64_t next = before.next_entity_id;
        std::vector<std::pair<std::uint64_t, std::uint64_t>> arrivals;
        const auto publish = [&](EntityId old, const Entity& entity) {
            require(!entity.returns && entity.tick_count == 0, "a new lifetime begins");
            arrivals.emplace_back(old.value, entity.id.value);
        };
        store.return_entities(bundle, 4, next, publish);
        require(arrivals.empty(), "not due at reload");
        auto exhausted = std::numeric_limits<std::uint64_t>::max() - 1;
        try {
            store.return_entities(bundle, 5, exhausted, publish);
            require(false, "ID exhaustion went unnoticed");
        } catch (const std::overflow_error&) {}
        require(arrivals.empty(), "failure cannot return just part of a batch");
        store.return_entities(bundle, 5, next, publish);
        store.return_entities(bundle, 5, next, publish);
        oracle.advance({});
        const auto loaded = of_kind(oracle.trace(), TraceKind::entity_loaded);
        require(arrivals.size() == 3 && loaded.size() == 3, "exactly one return per entity");
        for (std::size_t i = 0; i < arrivals.size(); ++i)
            require(arrivals[i] == std::pair{loaded[i].b, loaded[i].a}, "same ordered identity transitions as the oracle");
        WorldDump result;
        store.append_to(result.level(DimensionId::overworld), 5);
        canonicalize(result);
        const auto expected = oracle.dump();
        require(result.overworld().entities == expected.overworld().entities && next == expected.next_entity_id,
                "the resumed entities and global counter match the oracle");
    }
}
