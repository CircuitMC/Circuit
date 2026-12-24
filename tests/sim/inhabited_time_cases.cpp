// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <array>
#include <limits>

namespace {
using namespace circuit::test;

CIRCUIT_TEST("saved inhabited time survives loads, unloads, block changes and independent engine restores") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto dim : circuit::contracts::level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const ChunkKey key{dim, {-1, 2}};
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{175, 113};
        initial.next_entity_id = 1;
        initial.level(dim).chunks.push_back({.pos = key.pos, .generation = 2});
        const auto before = digest(initial);
        constexpr auto age = std::numeric_limits<std::int64_t>::max();
        initial.level(dim).chunks.front().inhabited_time = age;
        require(before != digest(initial), "the existing counter participates in the digest");
        auto strict = circuit::runtime::strict_engine_factory()(bundle, 42, {}, &initial);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 42, {}, &initial);
        Admissions admit;
        const auto step = [&](CommandBody cmd) {
            const auto inputs = admit({cmd}, [dim](auto) { return dim; });
            strict->advance(inputs);
            oracle->advance(inputs);
            const auto dump = strict->dump();
            require(dump == oracle->dump() && strict->trace() == oracle->trace(), "same lifecycle and traces");
            const auto& cells = dump.level(dim).chunks;
            require(std::ranges::count_if(cells, [&](const auto& c) {
                return c.inhabited_time != (c.pos == key.pos ? age : 0);
            }) == 0 && !cells.empty(), "only the imported column carries the counter");
        };
        step(ticket(1, key.pos, 0));
        step(place({-16, 64, 32}, blocks::stone()));
        step(RemoveTicket{1});
        const auto saved = strict->dump();
        strict = circuit::runtime::strict_engine_factory()(bundle, 42, {}, &saved);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 42, {}, &saved);
        step(ticket(2, key.pos, 0));
    }
}

CIRCUIT_TEST("inactive and negative inhabited times are rejected before either engine publishes a world") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            for (auto rules : {player_rules, portal_rules}) {
                const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
                WorldDump initial;
                initial.entity_namespace = circuit::entity::Uuid{175, 113};
                initial.next_entity_id = 1;
                initial.level(DimensionId::overworld).chunks.push_back({.pos = {0, 0}});
                require(factory(bundle, 42, {}, &initial) != nullptr, "legacy zero");
                initial.level(DimensionId::overworld).chunks.front().inhabited_time = rules == portal_rules ? -1 : 1;
                bool threw{};
                try { (void)factory(bundle, 42, {}, &initial); }
                catch (const std::invalid_argument&) { threw = true; }
                require(threw, "reject invalid column metadata");
            }
        }
    }
}

std::int64_t inhabited_age(const WorldDump& state, DimensionId dim, ChunkPos pos) {
    const auto& chunks = state.level(dim).chunks;
    const auto it = std::ranges::find(chunks, pos, &LevelDump::Chunk::pos);
    require(it != chunks.end(), "expected column to exist");
    return it->inhabited_time;
}

CIRCUIT_TEST("inhabited time follows horizontal distance once per active column across buffer rotations") {
    constexpr PlayerKey one{31, 32}, two{33, 34};
    constexpr ChunkPos center{0, 0}, edge{8, 0};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto dim : level_order) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{173, 112};
        initial.next_entity_id = 1;
        auto strict = circuit::runtime::strict_engine_factory()(bundle, 19, {}, &initial);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 19, {}, &initial);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> bodies, std::int64_t local, std::int64_t distant) {
            const auto before = strict->dump();
            const auto inputs = admit(std::move(bodies), [dim](auto) { return dim; });
            strict->advance(inputs);
            oracle->advance(inputs);
            const auto after = strict->dump();
            require(after == oracle->dump() && strict->trace() == oracle->trace(), "clock and frame parity");
            require(std::ranges::none_of(strict->trace(), [](const auto& e) { return e.kind == TraceKind::command_rejected; }),
                    "presence, ticket and block commands accepted");
            require(strict->changes() == circuit::runtime::changes_between(before, after) &&
                    strict->persistence() == circuit::runtime::persistence_between(before, after),
                    "clock-only and mixed updates report the exact columns in key order");
            require(inhabited_age(after, dim, center) == local && inhabited_age(after, dim, edge) == distant,
                    "each qualifying column advances once per tick");
        };

        const PlayerPresence boundary{one, {8, 65, 8}}, inside{one, {8.001, 65, 8}}, high{one, {8.001, 220, 8}};
        const PlayerPresence watching{two, {136, 65, 8}, true};
        step({ticket(1, center, 0), ticket(2, edge, 0), SetGameRule{"randomTickSpeed", 0},
              SetGameRule{"doMobSpawning", 0}, boundary, watching}, 1, 0);
        step({PlayerPresence{one, {7.999, 65, 8}}}, 2, 0);
        step({inside}, 3, 1);
        step({high}, 4, 2);
        step({PlayerPresence{two, high.position}}, 5, 3);
        step({}, 6, 4);
        step({}, 7, 5);
        step({boundary, watching}, 8, 5);
        step({}, 9, 5);
        step({place({0, 64, 0}, blocks::stone())}, 10, 5);
        step({PlayerPresence{one, {}, false, false}}, 10, 5);
        step({}, 10, 5);
        step({inside}, 11, 6);
        const auto saved = strict->dump();
        strict = circuit::runtime::strict_engine_factory()(bundle, 19, {}, &saved);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 19, {}, &saved);
        step({}, 12, 7);
        step({RemoveTicket{2}}, 13, 7);
        step({}, 14, 7);
        step({ticket(3, edge, 0)}, 15, 8);
    }
}

CIRCUIT_TEST("inhabited time does not wrap imported counters or start on earlier player rules") {
    constexpr DimensionId dim = DimensionId::overworld;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
        WorldDump world;
        world.entity_namespace = circuit::entity::Uuid{173, 114};
        world.next_entity_id = 1;
        const auto cap = rules == portal_rules ? std::numeric_limits<std::int64_t>::max() : 0;
        world.level(dim).chunks.push_back({.pos = {}, .inhabited_time = cap ? cap - 1 : 0});
        for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            auto engine = factory(bundle, 17, {}, &world);
            Admissions admit;
            engine->advance(admit({ticket(1, {}, 0), PlayerPresence{{23, 29}, {8, 64, 8}}}));
            for (Tick i = 0; i < 4; ++i) {
                require(inhabited_age(engine->dump(), dim, {}) == cap, "clock stays representable");
                const auto before = engine->dump();
                engine->advance({});
                const auto after = engine->dump();
                require(engine->persistence() == circuit::runtime::persistence_between(before, after),
                        "expiration of the reload delay must still be published");
                const bool dirty = std::ranges::find(engine->persistence().columns, ChunkKey{dim, {}}) !=
                                   engine->persistence().columns.end();
                require(dirty == (i + 1 == reload_resume), "only the end of the reload delay dirties the column");
            }
        }
    }
}

CIRCUIT_TEST("inhabited time follows versioned ticket rings even beyond simulation distance") {
    constexpr DimensionId dim = DimensionId::overworld;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{173, 116};
        initial.next_entity_id = 1;
        const PlayerPresence player{{1, 2}, {8.5, 65, 8.5}};
        for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            auto engine = factory(bundle, 17, {}, &initial);
            Admissions admit;
            engine->advance(admit({AddTicket{1, {}, 4, TicketType::player_loading, 31},
                                   AddTicket{2, {}, 0, TicketType::player_simulation, 28}, player}));
            for (int i = 1; i < 20; ++i) engine->advance({});
            const bool extended = bundle.protocol == 772;
            const auto first = engine->dump();
            for (int x = 0; x <= 6; ++x)
                require(inhabited_age(first, dim, {x, 0}) == (x <= (extended ? 5 : 4) ? 20 : 0), "player only");
            engine->advance(admit({ticket(3, {6, 0}, 0)}));
            for (int i = 1; i < 21; ++i) engine->advance({});
            const auto second = engine->dump();
            const auto with_six = extended ? std::array{41, 41, 41, 41, 41, 41, 21, 21, 0}
                                           : std::array{41, 41, 41, 41, 41, 0, 21, 0, 0};
            for (int x = 0; x <= 8; ++x)
                require(inhabited_age(second, dim, {x, 0}) == with_six[x], "forced ticket at six");
            engine->advance(admit({RemoveTicket{3}, ticket(4, {7, 0}, 0)}));
            for (int i = 1; i < 16; ++i) engine->advance({});
            const auto third = engine->dump();
            const auto with_seven = extended ? std::array{57, 57, 57, 57, 57, 57, 37, 37, 16}
                                             : std::array{57, 57, 57, 57, 57, 0, 21, 16, 0};
            for (int x = 0; x <= 8; ++x)
                require(inhabited_age(third, dim, {x, 0}) == with_seven[x], "forced ticket at seven");
        }
    }
}

CIRCUIT_TEST("a column that only grows older is written without an announcement or new light") {
    constexpr DimensionId dim = DimensionId::overworld;
    constexpr ChunkKey near{dim, {0, 0}};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{173, 117};
        initial.next_entity_id = 1;
        auto strict = circuit::runtime::strict_engine_factory()(bundle, 23, {}, &initial);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 23, {}, &initial);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> bodies = {}) {
            const auto before = strict->dump();
            const auto inputs = admit(std::move(bodies));
            strict->advance(inputs);
            oracle->advance(inputs);
            const auto after = strict->dump();
            require(after == oracle->dump() && strict->trace() == oracle->trace(), "same world");
            require(strict->changes() == circuit::runtime::changes_between(before, after) &&
                    strict->changes() == oracle->changes() &&
                    strict->persistence() == circuit::runtime::persistence_between(before, after) &&
                    strict->light_candidates() == oracle->light_candidates(), "both projections and the light work");
            return after;
        };
        const auto announced = [&](ChunkKey key) {
            return std::ranges::contains(strict->changes().chunks, std::pair{key.dimension, key.pos});
        };
        // The item changes in every tick, so its column is compared as a
        // touched one. Its neighbors are never touched.
        step({ticket(1, {0, 0}, 1), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0},
              PlayerPresence{{1, 2}, {8, 65, 8}}});
        require(announced(near), "a new column");
        step({place({1, 63, 1}, blocks::stone()), SpawnItem{{1.5, 64, 1.5}, {}, {1, 1}, 32767, 0}});
        require(std::ranges::none_of(strict->trace(), [](const auto& e) { return e.kind == TraceKind::command_rejected; }), "accepted");
        for (Tick i = 0; i <= reload_resume; ++i) step();
        for (int i = 0; i < 5; ++i) {
            const auto age = inhabited_age(strict->dump(), dim, near.pos);
            const auto after = step();
            require(inhabited_age(after, dim, near.pos) == age + 1, "the column grows older");
            require(!strict->changes().entities.empty(), "the item changes");
            require(strict->changes().chunks.empty(), "age is not announced");
            require(strict->light_candidates().empty(), "nor does it ask for light");
            std::vector<ChunkKey> older;
            for (const auto& c : after.level(dim).chunks) if (c.inhabited_time) older.push_back({dim, c.pos});
            require(older.size() >= 9 && strict->persistence().columns == older, "every older column is written");
        }
        // A wider ticket gives the columns around the square a new level.
        // Those that age in the same tick are announced all the same.
        const auto before = strict->dump();
        const auto after = step({ticket(2, {0, 0}, 3)});
        int both = 0;
        for (const auto& old : before.level(dim).chunks) {
            const auto now = std::ranges::find(after.level(dim).chunks, old.pos, &LevelDump::Chunk::pos);
            auto same = old;
            same.inhabited_time = now->inhabited_time;
            require(announced({dim, old.pos}) == (same != *now), "exactly the columns with another change");
            both += same != *now && old.inhabited_time != now->inhabited_time;
        }
        require(both > 0, "a column with both changes");
        step();
        require(strict->changes().chunks.empty() && !strict->light_candidates().empty(), "and may bring light");
    }
}

CIRCUIT_TEST("a column's generation can be read without its contents") {
    constexpr ChunkKey key{DimensionId::the_nether, {-3, 4}};
    for (auto id : {"java-1.21.4", "java-1.21.8"})
        for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            auto engine = factory(**BundleRegistry::select_for_simulation(id), 5, {}, nullptr);
            Admissions admit;
            const auto step = [&](CommandBody body) {
                engine->advance(admit({std::move(body)}, [&](auto) { return key.dimension; }));
                const auto column = engine->column(key);
                require(engine->generation(key) == (column ? std::optional(column->generation) : std::nullopt), "as in the snapshot");
                return engine->generation(key);
            };
            require(!engine->generation(key), "a column that never existed");
            const auto first = step(ticket(1, key.pos, 0));
            require(first && !step(RemoveTicket{1}), "loaded, then unloaded");
            require(step(ticket(2, key.pos, 0)) == *first + 1, "loaded again");
        }
}
} // namespace
