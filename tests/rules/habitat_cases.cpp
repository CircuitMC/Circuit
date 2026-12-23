// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/passive_spawn.hpp"
#include "../../src/gameplay/spawn_population.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "rule_stub.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <set>

namespace {
using namespace circuit::test;
using namespace circuit::gameplay::animal;

CIRCUIT_TEST("ambient groups use both a player exclusion and the world spawn exclusion") {
    const BlockPos spawn{-80, -60, 0};
    std::array players{Presence{{1, 1}, {.5, -60, .5}}, Presence{{2, 2}, {32.5, -60, .5}, true}};
    require(!natural_range(players, spawn, {24.5, -60, .5}), "the 24 block player boundary is excluded");
    require(natural_range(players, spawn, {std::nextafter(24.5, 25.), -60, .5}), "just beyond that boundary");
    require(natural_range(players, spawn, {128.5, -60, .5}) &&
            !natural_range(players, spawn, {128.5, -59, .5}), "three dimensional far bound");
    require(!natural_range(players, spawn, {-80.5, -60, .5}), "too close to spawn");
    players[1].spectator = false;
    require(!natural_range(players, spawn, {32.5, -60, .5}), "a second active player near the candidate");
    for (auto& player : players) player.spectator = true;
    require(!natural_range(players, spawn, {32.5, -60, .5}) && passive_limit(players) == 0, "spectators only");
}

CIRCUIT_TEST("passive group capacity uses the union of nearby chunks and keeps unsupported weight") {
    std::array players{Presence{{1, 1}, {-.5, -60, .5}}, Presence{{2, 2}, {-1.5, -60, .5}}};
    require(passive_limit(players) == 10, "shared area");
    players[1].position.x += 16 * 8;
    require(passive_limit(players) == 14, "partially overlapping");
    players[1].position.x += 16 * 9;
    require(passive_limit(players) == 20, "disjoint");
    players[1].spectator = true;
    require(passive_limit(players) == 10, "spectators cannot enlarge a habitat");
    std::array<unsigned, 5> draw{};
    for (unsigned i = 0; i < 46; ++i) {
        const auto species = plains_species(i);
        ++draw[species ? static_cast<unsigned>(*species) : 0];
    }
    require(draw == std::array<unsigned, 5>{6, 10, 8, 12, 10}, "horse and donkey draws remain misses");
}

CIRCUIT_TEST("grass placement never loads an adjacent column or borrows light from a rejected site") {
    struct Site final : circuit::test::rules::RuleStub {
        using RuleStub::RuleStub;
        BlockState soil = registry_block("grass_block"), ceiling = blocks::air();
        std::uint8_t ambient = 9;
        int reads{}, lights{};
        BlockState load_block(BlockPos p) override {
            require(p.x >= 0, "no missing column read");
            ++reads;
            return p.y == -61 ? soil : p.y == -59 ? ceiling : blocks::air();
        }
        std::optional<Generation> chunk_generation(ChunkPos c) override {
            if (c.x < 0) return {};
            return Generation{1};
        }
        std::uint8_t light(BlockPos) override { ++lights; return ambient; }
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Site view(*BundleRegistry::select_for_replay(game, portal_rules).value());
        SpawnSite p{AnimalSpecies::cow, 0, {-.5, -60, .5}};
        require(!grass_site(view, p, {}) && !view.reads && !view.lights, "cold site");
        p.feet.x = .5;
        require(grass_site(view, p, {}), "grass at light nine");
        view.ambient = 8;
        require(!grass_site(view, p, {}), "dim grass");
        view.ambient = 15;
        view.ceiling = blocks::stone();
        require(!grass_site(view, p, {}), "no room");
        p.species = AnimalSpecies::chicken;
        require(grass_site(view, p, {}), "room for a bird");
        const std::array occupied{physics::box_at(p.feet, .9, 1.4)};
        require(!grass_site(view, p, occupied), "another body");
        view.soil = blocks::stone();
        require(!grass_site(view, p, {}), "wrong support");
    }
}

CIRCUIT_TEST("monster spawning shares the area calculation and keeps separate local limits") {
    using namespace circuit::gameplay::spawning;
    std::array players{Presence{{1, 1}, {8., -60, 8.}}, Presence{{2, 2}, {8., 128, 8.}}};
    require(population_limit(players, 70) == 70, "one shared square");
    players[1].position.x += 16 * 8;
    require(population_limit(players, 70) == 102, "overlapping squares round down only once");
    Census shared(players, 70);
    for (int i = 0; i < 70; ++i) shared.add({0, 0});
    require(!shared.full() && !shared.open({0, 0}) && shared.open({1, 0}),
            "the second player is exactly 128 from the first cell and covers the next");
    for (int i = 0; i < 32; ++i) shared.add({8, 0});
    require(shared.full(), "global cap despite remaining local capacity");
    players[1].position.x += 16 * 9;
    require(population_limit(players, 70) == 140, "disjoint players");
    players[1].spectator = true;
    require(population_limit(players, 70) == 70, "observer adds no capacity");
    players[0].spectator = true;
    require(Census(players, 70).full(), "no spawning area");
}

CIRCUIT_TEST("monster spawning population agrees with explicit square unions on overlapping player layouts") {
    using circuit::gameplay::spawning::population_limit;
    const auto verify = [](std::vector<Presence> players) {
        std::set<ChunkPos> union_of_cells;
        for (const auto& p : players) {
            if (p.spectator || !circuit::contracts::within_border(p.position)) continue;
            const auto start = circuit::contracts::chunk_of(circuit::contracts::block_of(p.position));
            for (int x = -8; x <= 8; ++x)
                for (int z = -8; z <= 8; ++z)
                    union_of_cells.insert({start.x + x, start.z + z});
        }
        for (auto cap : {10u, 70u}) {
            const auto expected = union_of_cells.size() * cap / 289;
            require(population_limit(players, cap) == expected, "one rounding after the full union");
            std::ranges::reverse(players);
            require(population_limit(players, cap) == expected, "independent of input order");
        }
    };
    verify({});
    verify({{{1, 1}, {-.5, 0., .5}, true}, {{2, 2}, {3e7, 10., .5}}});
    verify({{{1, 1}, {-3e7, 0., -3e7}}, {{2, 2}, {3e7 - .5, 10., 3e7 - .5}}});
    for (const int step : {0, 1, 2, 5, 8, 14, 16, 17, 18, 60}) {
        std::vector<Presence> players;
        for (int i = 0; i < 29; ++i) {
            const auto x = ((i * 3) % 9 - 4) * step;
            const auto z = ((i * 5) % 7 - 3) * step;
            const auto key = static_cast<std::uint64_t>(i + 1);
            players.push_back({{key, 7}, {x * 16. - .5, -60., z * 16. + .5}, i % 6 == 1});
            if (i % 5 == 0) players.push_back({{key, 9}, {x * 16. - 1.5, 170., z * 16. + 4.5}});
        }
        verify(players);
    }
}


CIRCUIT_TEST("spawn density follows actual source positions across costs and category boundaries") {
    using namespace circuit::gameplay;
    using Cost = BiomePopulation::Cost;
    spawning::Potential field;
    const Cost charged{"minecraft:skeleton", EntityKind::skeleton, 2., 1.1};
    const BlockPos origin{-1, 60, -1};
    field.add({2, 64, -1}, 2.5);
    require(field.permits(origin, charged), "three-dimensional separation");
    field.add({-1, 60, 4}, .5);
    require(!field.permits(origin, charged), "additional source exceeds budget");
    require(!field.permits({-1, 60, 4}, charged), "a coincident positive charge excludes the site");
    require(field.permits({-1, 60, 4}, {"minecraft:cow", EntityKind::cow, 0., 0.}), "uncharged type");
    BiomePopulation table;
    table.costs.push_back(charged);
    spawning::Potential pair;
    require(pair.reserve(origin, EntityKind::skeleton, &table) && !pair.reserve({1, 60, -1}, EntityKind::skeleton, &table)
            && pair.reserve({3, 60, -1}, EntityKind::skeleton, &table), "rejected spawns never consume density");
}
} // namespace
