// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/body_candidates.hpp"
#include "../../src/runtime/strict_world.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
using rt::detail::StrictWorld;
constexpr auto surface = DimensionId::overworld;
constexpr auto end = DimensionId::the_end;

// The broad phase counts even the occupants of suspended columns. Recount
// from the oracle's complete snapshot, independently of the runtime's ID index.
void check_counts(const StrictWorld& world, const WorldDump& state) {
    for (auto id : level_order) {
        const auto& level = world.level(id);
        std::size_t wide{}, dragons{};
        for (const auto& e : state.level(id).entities) {
            if (circuit::gameplay::detail::needs_wide_search(e, false)) ++wide;
            if (e.kind == EntityKind::ender_dragon) ++dragons;
        }
        require(level.wide_bodies == wide && level.dragons == dragons, "wide body counts match a fresh scan");
    }
}

CIRCUIT_TEST("wide body counts follow removal, suspension, restart and portal travel") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump state;
        state.entity_namespace = circuit::entity::Uuid{73, 51};
        state.next_entity_id = 1;
        std::unique_ptr<StrictWorld> world;
        std::unique_ptr<rt::Engine> oracle;
        rt::ChangeFeed previous;
        Admissions admit;
        const auto restart = [&] {
            world = std::make_unique<StrictWorld>(bundle, 3, rt::EngineOptions{}, &state);
            oracle = circuit::oracle::oracle_engine_factory()(bundle, 3, {}, &state);
            previous = {};
            require(world->dump() == oracle->dump(), "same restored world");
            check_counts(*world, oracle->dump());
        };
        const auto step = [&](std::vector<CommandBody> input = {}) {
            const auto commands = admit(std::move(input));
            world->advance(commands, previous);
            oracle->advance(commands);
            state = oracle->dump();
            previous = std::move(world->published.feed);
            require(world->dump() == state && world->records == oracle->trace() && previous == oracle->changes() &&
                    world->published.dirty == oracle->persistence(), "same world, changes and dirty columns");
            check_counts(*world, state);
        };
        restart();
        step({ticket(1, {}, 1), SetDifficulty{2}, SetGameRule{"doMobSpawning", 0}});
        SummonEntity dragon{"minecraft:ender_dragon", {4.5, 64., 4.5}, {}};
        dragon.dragon.emplace();
        step({dragon});
        require(world->level(surface).dragons == 1, "the dragon needs the extra search only for its parts");
        const auto id = state.overworld().entities.front().id;
        SpawnGroundMob slime{.species = GroundSpecies::slime, .position = {.5, 64.2, .5}, .health = 1.f,
                             .no_ai = true, .no_gravity = true, .persistent = true, .slime_size = 1};
        step({RemoveEntity{id}, slime, slime});
        require(world->level(surface).dragons == 0 && world->level(surface).wide_bodies == 2, "two wide bodies");
        step({RemoveEntity{state.overworld().entities.front().id}});
        require(world->level(surface).wide_bodies == 1, "one slime left");
        step({RemoveTicket{1}});
        require(!world->level(surface).loaded.contains({}) && world->level(surface).wide_bodies == 1,
                "the suspended slime still counts");
        restart();
        step({ticket(2, {}, 1)});
        for (Tick i = 0; i < reload_resume; ++i) step();
        require(world->level(surface).loaded.contains({}) && world->level(surface).wide_bodies == 1,
                "reloading counts the slime only once");
        step({place({0, 64, 0}, registry_block("end_portal"))});
        step();
        require(!world->level(surface).wide_bodies && world->level(end).wide_bodies == 1, "slime crossed the portal");
        restart();
    }
}
} // namespace
