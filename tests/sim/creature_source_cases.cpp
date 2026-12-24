// SPDX-License-Identifier: AGPL-3.0-only
// Every source of every creature in every dimension. The program checks
// after each tick that the world can be saved and opened again
// (tests/support/saved_ticks.cpp); these cases bring the creatures.
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include <algorithm>
#include <array>
#include <format>

namespace {
using namespace circuit::test;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};
constexpr std::array levels{DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end};
constexpr PlayerKey user{41, 58};
constexpr PlayerPresence near{user, {8.5, 64, 2.5}};
constexpr BlockPos cage{8, 65, 8};

enum class Source { cage, cart, trial, egg };

constexpr std::array source_names{"spawner", "spawner minecart", "trial spawner", "spawn egg"};

struct Ground : dispenser::Rack {
    using Rack::Rack;
    BlockState part(std::string_view name) const {
        return BlockState::registered(registry::block(registry::find_block(bundle.schema.content_release, name).value()).default_state);
    }
    // Grass for animals, with lamps in it or dark, and a pool for fish.
    WorldDump prepare(bool lit) {
        std::vector<CommandBody> field{SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"randomTickSpeed", 0},
                                       SetGameRule{"doMobSpawning", 0}, near, PlayerMode{user, 0},
                                       PlayerEffect{user, 11, 4, -1}};
        for (int x = 1; x <= 14; ++x) for (int z = 1; z <= 14; ++z) {
            const bool lamp = lit && x % 4 == 0 && z % 4 == 1;
            field.push_back(place({x, 63, z}, part(lamp ? "glowstone" : "grass_block")));
            if (x > 11 && z > 4) field.push_back(place({x, 64, z}, part("water")));
        }
        const auto list = admit(std::move(field), [&](std::size_t i) { return i < 4 ? DimensionId::overworld : level; });
        strict->advance(list);
        oracle->advance(list);
        return strict->dump();
    }
    std::vector<CommandBody> source(Source from, EntityKind kind) const {
        PassiveSpawner clock{AnimalSpecies::cow, 1, 20, 20, 8, 3, 16, 3};
        require(set_spawner_target(clock, kind), "supported choice");
        const std::string id(entity_kind_name(kind));
        switch (from) {
        case Source::cage: return {near, SetBlock{cage, part("spawner").raw(), {}, true, clock}};
        case Source::cart: {
            SummonEntity cart{"minecraft:spawner_minecart", {8.5, 64, 8.5}, {}};
            cart.cart.emplace().cage = clock;
            return {near, std::move(cart)};
        }
        case Source::trial: {
            trial::Config config;
            trial::Spawn choice;
            choice.id = id;
            config.potentials.push_back({std::move(choice), 1});
            config.interval = 1;
            trial::Spawner s;
            s.normal = s.ominous = config;
            SetBlock set{cage, part("trial_spawner").raw(), {}, true};
            set.trial = trial::Record(std::move(s));
            return {near, SetGameRule{"doMobSpawning", 1}, std::move(set)};
        }
        case Source::egg: {
            const auto egg = items::by_name(id + "_spawn_egg");
            if (!egg) return {};
            return {near, SetPlayerSlot{user, hotbar_first, {*egg, 4}},
                    PlayerUse{user, hotbar_first, {8, 63, 8}, Direction::up, Direction::north, Direction::north, false, true, 3, 3}};
        }
        }
        return {};
    }
};

// One case for each source and dimension, so that they run in shards.
void sweep(Source from, DimensionId level) {
    std::size_t kinds = 0;
    for (auto game : games) {
        Ground g(game, level);
        const auto empty = g.strict->dump();
        const auto bright = g.prepare(true);
        g.open(empty);
        const auto dark = g.prepare(false);
        for (const auto& kind : spawner_kinds) {
            if (kind == EntityKind::happy_ghast && g.bundle.protocol == 769) continue;
            // Every kind comes on both versions, but from two sources each.
            if ((static_cast<std::size_t>(&kind - spawner_kinds.data()) + static_cast<std::size_t>(from) +
                 (g.bundle.protocol == 769)) % 2 && kind != EntityKind::happy_ghast) continue;
            fault_subject(std::format("a {} from a {} on {}", entity_kind_name(kind),
                                      source_names[static_cast<std::size_t>(from)], game));
            // Animals need light and monsters the dark.
            bool born = false;
            for (const auto* field : {&dark, &bright}) {
                if (born) break;
                try {
                    g.open(*field);
                    auto input = g.source(from, kind);
                    if (input.empty()) break;
                    auto state = g.step(std::move(input));
                    const auto seen = [&] {
                        return std::ranges::contains(state.level(level).entities, kind, &Entity::kind);
                    };
                    // A trial first warms up.
                    const int patience = from == Source::trial ? 90 : 8;
                    for (int i = 0; i < patience && !(born = seen()); ++i) state = g.step({near});
                    for (int i = 0; i < 45 && born; ++i) state = g.step({near});
                } catch (const std::exception& e) {
                    // The server does not admit such a command. A world that
                    // already holds the source is another matter.
                    if (std::string_view(e.what()) != "strict: unsupported command") note_fault(e.what(), "in a tick");
                }
            }
            kinds += born;
        }
    }
    require(kinds > 20, std::format("only {} kinds came", kinds));
}

CIRCUIT_TEST("a world with creatures from spawners can always be saved") { sweep(Source::cage, DimensionId::overworld); }
CIRCUIT_TEST("a Nether with creatures from spawners can always be saved") { sweep(Source::cage, DimensionId::the_nether); }
CIRCUIT_TEST("an End with creatures from spawners can always be saved") { sweep(Source::cage, DimensionId::the_end); }
CIRCUIT_TEST("a world with creatures from spawner minecarts can always be saved") { sweep(Source::cart, DimensionId::overworld); }
CIRCUIT_TEST("a Nether with creatures from spawner minecarts can always be saved") { sweep(Source::cart, DimensionId::the_nether); }
CIRCUIT_TEST("an End with creatures from spawner minecarts can always be saved") { sweep(Source::cart, DimensionId::the_end); }
CIRCUIT_TEST("a world with creatures from trial spawners can always be saved") { sweep(Source::trial, DimensionId::overworld); }
CIRCUIT_TEST("a Nether with creatures from trial spawners can always be saved") { sweep(Source::trial, DimensionId::the_nether); }
CIRCUIT_TEST("an End with creatures from trial spawners can always be saved") { sweep(Source::trial, DimensionId::the_end); }
CIRCUIT_TEST("a world with creatures from spawn eggs can always be saved") { sweep(Source::egg, DimensionId::overworld); }
CIRCUIT_TEST("a Nether with creatures from spawn eggs can always be saved") { sweep(Source::egg, DimensionId::the_nether); }
CIRCUIT_TEST("an End with creatures from spawn eggs can always be saved") { sweep(Source::egg, DimensionId::the_end); }
} // namespace
