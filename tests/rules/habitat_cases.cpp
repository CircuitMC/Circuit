// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/passive_spawn.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "rule_stub.hpp"
#include <array>
#include <cmath>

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
} // namespace
