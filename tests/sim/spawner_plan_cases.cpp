// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/spawner.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <format>
#include <map>

// Spawners with several candidates, light rules and data of their creatures,
// recorded on both official servers (spawnerA).
namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
namespace cage = circuit::contracts::cage;
constexpr auto level = DimensionId::overworld;
constexpr BlockPos pos{8, 64, 8};

struct Yard {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    explicit Yard(std::string_view game) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        options.flat_layers = {{"minecraft:stone", 127}, {"minecraft:grass_block", 1}};
        options.overworld_spawn = {0, 64, 0};
        WorldDump empty;
        empty.entity_namespace = circuit::entity::Uuid{155, 281};
        empty.next_entity_id = 1;
        open(empty);
        step({ticket(1, {}, 2), SetGameRule{"doMobSpawning", 0}, SetGameRule{"randomTickSpeed", 0}, SetDifficulty{2},
              SetGameRule{"doDaylightCycle", 0}, SetGameRule{"doWeatherCycle", 0}, SetDayTime{6000},
              PlayerPresence{{17, 20}, {8.5, 80., 8.5}}});
        for (int i = 0; i < 3; ++i) step();
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
    }
    WorldDump step(std::vector<CommandBody> input = {}) {
        const auto commands = admit(std::move(input));
        strict->advance(commands);
        oracle->advance(commands);
        const auto state = strict->dump();
        require(state == oracle->dump() && digest(state) == digest(oracle->dump()) && strict->trace() == oracle->trace() &&
                strict->events() == oracle->events() && strict->changes() == oracle->changes() &&
                strict->persistence() == oracle->persistence(), "both engines draw the same creature");
        return state;
    }
    std::vector<Entity> born(std::vector<CommandBody> input = {}) {
        const auto state = step(std::move(input));
        std::vector<Entity> out;
        for (const auto& e : of_kind(strict->trace(), TraceKind::entity_spawned))
            for (const auto& body : state.level(level).entities) if (body.id.value == e.a) out.push_back(body);
        return out;
    }
};

cage::Candidate named(std::string id) {
    cage::Candidate c;
    c.creature.id = std::move(id);
    return c;
}

SetBlock spawner(cage::Plan plan, EntityKind kind) {
    PassiveSpawner clock{AnimalSpecies::cow, 1, 1, 1, 4, 64, 32, 4};
    require(circuit::gameplay::set_spawner_target(clock, kind), "known target");
    return {pos, registry_block("spawner").raw(), {}, true, clock, {}, {}, {}, {}, {}, cage::Record(std::move(plan))};
}

CIRCUIT_TEST("a spawner draws the creature of each next pulse by weight") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Yard yard(game);
        const cage::Plan plan{named("minecraft:cow"), {{named("minecraft:pig"), 1}, {named("minecraft:sheep"), 3}}};
        yard.step({spawner(plan, EntityKind::cow)});
        std::map<EntityKind, int> pulses;
        std::optional<EntityKind> first;
        for (int turn = 0; turn < 240; ++turn) {
            const auto group = yard.born();
            if (group.empty()) continue;
            if (!first) first = group.front().kind;
            ++pulses[group.front().kind];
            for (const auto& e : group) require(e.kind == group.front().kind, "one kind per pulse");
            // Clear the crowd and carry on from the saved state.
            auto state = yard.strict->dump();
            state.level(level).entities.clear();
            if (turn < 40) yard.open(state);
            else { std::vector<CommandBody> gone; for (const auto& e : group) gone.push_back(RemoveEntity{e.id}); yard.step(std::move(gone)); }
        }
        require(first == EntityKind::cow && pulses[EntityKind::cow] == 1, "SpawnData comes first and only once");
        require(pulses[EntityKind::pig] >= 4 && pulses[EntityKind::sheep] > pulses[EntityKind::pig],
                std::format("{} pigs, {} sheep", pulses[EntityKind::pig], pulses[EntityKind::sheep]));
    }
}

CIRCUIT_TEST("a spawner without SpawnData draws before its first pulse") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Yard yard(game);
        const cage::Plan plan{{}, {{named("minecraft:pig"), 1}, {named("minecraft:sheep"), 1000000}}};
        const auto placed = yard.step({spawner(plan, EntityKind::pig)});
        require(!placed.level(level).block_entities.at(0).second.plan->drawn(), "nothing drawn at placement");
        std::vector<Entity> group;
        for (int turn = 0; turn < 40 && group.empty(); ++turn) group = yard.born();
        require(!group.empty() && group.front().kind == EntityKind::sheep, "by weight, not the first of the list");
    }
}

CIRCUIT_TEST("light rules and data of a candidate replace the usual ones") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto zombie = named("minecraft:zombie");
        const auto births = [&](const cage::Candidate& c) {
            Yard yard(game);
            yard.step({spawner({c, {{c, 1}}}, EntityKind::zombie)});
            std::vector<Entity> out;
            for (int turn = 0; turn < 40 && out.empty(); ++turn) out = yard.born();
            return out;
        };
        require(births(zombie).empty(), "no zombie at noon");
        zombie.light = cage::LightRule{};
        require(!births(zombie).empty(), "any light will do");
        zombie.light = cage::LightRule{0, 15, 0, 14};
        require(births(zombie).empty(), "not under the open sky");
        zombie.light = cage::LightRule{};
        zombie.creature.no_ai = zombie.creature.persistent = zombie.creature.baby = true;
        zombie.creature.position = Vec3{11.5, 66., 11.5};
        const auto group = births(zombie);
        require(group.size() == 1 && group[0].position == Vec3{11.5, 66., 11.5}, "one place holds one body");
        const auto& body = group[0].undead();
        require(body.no_ai && body.persistent && group[0].zombie().baby && !body.silent && body.loadout.get().equipment ==
                decltype(body.loadout.get().equipment){}, "its own data and nothing else");
    }
}
} // namespace
