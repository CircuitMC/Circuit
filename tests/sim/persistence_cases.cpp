// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit::test;
using circuit::runtime::ChangeFeed;
using circuit::runtime::Engine;
using circuit::runtime::PersistenceChanges;
using circuit::runtime::persistence_between;

constexpr auto overworld = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;

void compare_restart(const Engine& uninterrupted, const Engine& restored) {
    require(uninterrupted.dump() == restored.dump() && uninterrupted.trace() == restored.trace() &&
            uninterrupted.changes() == restored.changes() && uninterrupted.persistence() == restored.persistence(),
            "same tick state, trace, changes and persistence after restart");
}
} // namespace

CIRCUIT_TEST("persistence clears the last pending lamp tick with no final changes") {
    constexpr BlockPos lamp{2, 0, 5}, lever{1, 0, 5};
    for (const auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(release);
        auto engine = make_engine(bundle, 7);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0},
                               SetGameRule{"doWeatherCycle", 0}, SetGameRule{"doDaylightCycle", 0}}));
        engine->advance(admit({place(lamp, blocks::lamp()), place(lever, blocks::lever(true)), use_lever(lever), use_lever(lever)}));
        engine->advance({});
        engine->advance({});
        const auto before = engine->dump();
        engine->advance({});
        const auto after = engine->dump();
        require(before.overworld().ticks.size() == 1 && after.overworld().ticks.empty() && state_at(after, lamp).flag() &&
                engine->changes() == ChangeFeed{}, "consuming a powered lamp tick leaves the lamp on");
        require(engine->persistence() == PersistenceChanges{true, {overworld}, {{overworld, {0, 0}}}},
                "save the empty queue, level activity and world clock");

        auto restored = restore_engine(bundle, 7, after);
        require(restored->persistence() == PersistenceChanges{}, "restart begins at a clean boundary");
        auto omitted = after;
        omitted.level(overworld).ticks = before.overworld().ticks;
        auto stale = restore_engine(bundle, 7, omitted);
        for (Tick t = 6; t <= 9; ++t) {
            const auto input = t == 6 ? admit({use_lever(lever)}) : std::vector<Command>{};
            engine->advance(input);
            restored->advance(input);
            stale->advance(input);
            compare_restart(*engine, *restored);
            require(state_at(restored->dump(), lamp).flag() == (t < 9) && !state_at(stale->dump(), lamp).flag(),
                    "retaining the stale queue switches the lamp off three ticks early");
        }
    }
}

CIRCUIT_TEST("persistence retains a consumed entity id across dimensions with no final changes") {
    const SpawnItem item{{4.5, 5.25, 4.5}, {}, {items::stone, 1}};
    for (const auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(release);
        auto engine = make_engine(bundle, 7);
        Admissions admit;
        engine->advance(admit({ticket(1, {0, 0}, 0), ticket(2, {0, 0}, 0), SetGameRule{"randomTickSpeed", 0},
                               SetGameRule{"doWeatherCycle", 0}, SetGameRule{"doDaylightCycle", 0}},
                              [](auto i) { return i == 1 ? nether : overworld; }));
        const auto before = engine->dump();
        engine->advance(admit({item, RemoveEntity{EntityId{1}}}));
        const auto after = engine->dump();
        require(after.next_entity_id == 2 && after.overworld().entities.empty() && engine->changes() == ChangeFeed{},
                "same-tick creation and removal consume an id");
        require(engine->persistence() == PersistenceChanges{true, {overworld, nether}, {}},
                "both levels are active but neither column changed");

        auto omitted = after;
        omitted.next_entity_id = before.next_entity_id;
        require(persistence_between(omitted, after) == PersistenceChanges{true, {}, {}},
                "the global allocator is persistent even with identical clocks");
        auto restored = restore_engine(bundle, 7, after);
        auto stale = restore_engine(bundle, 7, omitted);
        const auto input = admit({place({4, 5, 4}, blocks::stone()), item}, [](auto) { return nether; });
        engine->advance(input);
        restored->advance(input);
        stale->advance(input);
        compare_restart(*engine, *restored);
        const auto correct = restored->dump().level(nether).entities.at(0);
        const auto reused = stale->dump().level(nether).entities.at(0);
        require(correct.id == EntityId{2} && reused.id == EntityId{1} && correct.own_random != reused.own_random &&
                correct.position != reused.position, "id reuse changes the next Nether item's random state and movement");
    }
}

CIRCUIT_TEST("persistence preserves the sign of zero in a presence without loaded chunks") {
    for (const auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(release);
        auto engine = make_engine(bundle, 7);
        Admissions admit;
        const PlayerKey player{7, 1};
        engine->advance(admit({PlayerPresence{player, {0.0, 5, 3}}}));
        const auto before = engine->dump();
        engine->advance(admit({PlayerPresence{player, {-0.0, 5, 3}}}));
        const auto after = engine->dump();
        auto skipped = after;
        skipped.levels = before.levels;
        require(before.levels == after.levels && digest(skipped) != digest(after),
                "equal coordinates can have different stored bits");
        require(engine->persistence() == PersistenceChanges{true, {DimensionId::overworld}, {}},
                "preserve the sign bit even though the level activity clock stood still");
    }
}

CIRCUIT_TEST("persistence marks both ends of a move and removes stale column records") {
    WorldDump start;
    auto& l = start.level(nether);
    for (const ChunkPos p : {ChunkPos{-1, 0}, ChunkPos{0, 0}, ChunkPos{1, 0}})
        l.chunks.push_back({p, 0, ChunkLevel::entity_ticking, 31, 31});
    auto& e = l.entities.emplace_back();
    e.id = {1};
    e.position = {16.5, 2, 3};
    start.next_entity_id = 2;
    auto end = start;
    auto& current = end.level(nether);
    current.entities.front().position.x = -0.125;
    const PersistenceChanges moved{false, {}, {{nether, {-1, 0}}, {nether, {1, 0}}}};
    require(persistence_between(start, end) == moved && persistence_between(end, start) == moved,
            "moving an entity dirties its old and new columns, with floor division at zero");

    const auto expect = [&](auto edit, ChunkPos key) {
        auto changed = start;
        edit(changed.level(nether));
        const PersistenceChanges one{false, {}, {{nether, key}}};
        require(persistence_between(start, changed) == one && persistence_between(changed, start) == one,
                "only the owning column changes, in either direction");
    };
    expect([](LevelDump& level) { level.entities.clear(); }, {1, 0});
    expect([](LevelDump& level) { level.entities.front().velocity.z = -0.0; }, {1, 0});
    expect([](LevelDump& level) { level.chunks.front().generation++; }, {-1, 0});
    expect([](LevelDump& level) { level.turn_offs.emplace_back(BlockPos{-2, 4, 0}, 1); }, {-1, 0});
    expect([](LevelDump& level) { level.ticks.push_back({TickList::fluid, {{3, 2, 1}, BlockType::water, 2, 0, 0}}); }, {0, 0});
    expect([](LevelDump& level) {
        level.blocks.emplace_back(BlockPos{0, 1, 0}, blocks::chest().raw());
        level.block_entities.emplace_back(BlockPos{0, 1, 0}, BlockEntity{});
    }, {0, 0});
    require(persistence_between(start, {}) == PersistenceChanges{true, {nether},
            {{nether, {-1, 0}}, {nether, {0, 0}}, {nether, {1, 0}}}}, "deleting a dimension removes every stored column");
}

CIRCUIT_TEST("persistence separates level queues and random state from world metadata") {
    WorldDump base;
    auto& level = base.level(overworld);
    level.chunks.push_back({{0, 0}, 0, ChunkLevel::entity_ticking, 31, 31});
    level.block_events = {{{0, 0, 1}, BlockType::chest, 1, 0}, {{0, 0, 2}, BlockType::chest, 1, 0}};
    const auto header = [&](auto edit) {
        auto changed = base;
        edit(changed.level(overworld));
        require(persistence_between(base, changed) == PersistenceChanges{false, {overworld}, {}}, "only the level header");
    };
    header([](LevelDump& l) { std::swap(l.block_events[0], l.block_events[1]); });
    header([](LevelDump& l) { ++l.next_suborder; });
    header([](LevelDump& l) { ++l.next_block_entity_order; });
    header([](LevelDump& l) { ++l.last_active; });
    header([](LevelDump& l) { ++l.random; });
    header([](LevelDump& l) { ++l.random_tick; });
    header([](LevelDump& l) { l.sequences.emplace_back("test", RandomSequence{1, 2}); });
    const auto world = [&](auto edit) {
        auto changed = base;
        edit(changed);
        require(persistence_between(base, changed) == PersistenceChanges{true, {}, {}}, "only the world header");
    };
    world([](WorldDump& d) { ++d.time; });
    world([](WorldDump& d) { ++d.started; });
    world([](WorldDump& d) { ++d.sequence_settings.salt; });
    world([](WorldDump& d) { d.weather.rain_level = -0.0f; });
    require(persistence_between(base, base) == PersistenceChanges{}, "unchanged checkpoint");
}
