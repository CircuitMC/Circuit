// SPDX-License-Identifier: AGPL-3.0-only
#include "transit.hpp"
#include <algorithm>

// Recorded with 980 portal blocks over 1200 ticks on both official servers
// (piglinB): 228, 395 and 591 piglins on easy, normal and hard on 1.21.4,
// 204, 405 and 587 on 1.21.8, and none on peaceful or without doMobSpawning.
namespace {
using namespace circuit::test;
using namespace circuit::test::transit;
constexpr auto games = {"java-1.21.4", "java-1.21.8"};
constexpr Opening tall{{8, 70, 8}, Direction::east, 6, 6};

const Entity* piglin(const WorldDump& state, DimensionId where) {
    const auto& list = state.level(where).entities;
    const auto it = std::ranges::find(list, EntityKind::zombified_piglin, &Entity::kind);
    return it == list.end() ? nullptr : &*it;
}

// The first piglin of a lit portal within `ticks`, at one random tick per
// block and tick on average.
std::optional<Entity> watch(std::string_view game, DimensionId where, std::uint8_t difficulty, bool spawning, int ticks) {
    Transit world(game);
    const auto there = [where](auto) { return where; };
    ignite(world, where, tall, 11);
    std::vector<CommandBody> rules{SetDifficulty{difficulty}, SetGameRule{"randomTickSpeed", 4096},
                                   SetGameRule{"doMobSpawning", spawning}};
    world.advance(world.admit(std::move(rules)));
    world.advance(world.admit({PlayerPresence{PlayerKey{41, 808}, {8.5, 90., 12.5}}}, there));
    for (int i = 0; i < ticks; ++i) {
        const auto state = world.advance({});
        if (const auto* found = piglin(state, where)) return *found;
    }
    return {};
}

CIRCUIT_TEST("a zombified piglin steps out of the lowest block of an Overworld portal") {
    for (auto game : games) {
        const auto found = watch(game, surface, 3, true, 200);
        require(found.has_value(), "3 in 2000 for each of 36 blocks and 200 ticks");
        require(found->position.y == 70. && found->position.z == 8.5 && found->position.x > 8. && found->position.x < 14. &&
                found->position.x - std::floor(found->position.x) == .5, "in the middle of a cell on the frame");
        require(found->gateway_wait == 300, "it does not leave through its own portal");
    }
}

CIRCUIT_TEST("no zombified piglin comes on peaceful, without mob spawning or in the Nether") {
    for (auto game : games) {
        require(!watch(game, surface, 0, true, 60), "peaceful");
        require(!watch(game, surface, 3, false, 60), "doMobSpawning false");
        require(!watch(game, lower, 3, true, 60), "Nether");
    }
}
} // namespace
