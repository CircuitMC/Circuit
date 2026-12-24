// SPDX-License-Identifier: AGPL-3.0-only
#include "transit.hpp"
#include <algorithm>

// The recordings despawnA and despawnB of both official servers: groups of 100
// mobs of a kind at one distance from the only player.
namespace {
using namespace circuit::test;
using namespace circuit::test::transit;
constexpr PlayerKey watcher{3, 9};

Entity idle(EntityKind kind, double distance, bool persistent = false) {
    Entity e{kind};
    e.id = {50};
    e.uuid = {50, 7};
    e.position = {.5 + distance, 119., .5};
    e.seeded = true;
    const auto still = [&](auto& m) {
        m.no_ai = m.no_gravity = true;
        m.persistent = persistent;
    };
    if (e.fish_family()) still(e.fish());
    else if (e.undead_family()) still(e.undead());
    else still(e.hostile_mob());
    return e;
}

const Entity* seen(const WorldDump& state) {
    const auto& all = state.level(surface).entities;
    return all.empty() ? nullptr : &all.front();
}

void place_alone(Transit& world, Entity e) {
    world.advance(world.admit({SetDifficulty{2}, PlayerPresence{watcher, {.5, 119., .5}}, SetGameRule{"doMobSpawning", 0}}));
    auto state = world.advance(world.admit({ticket(2, chunk_of(block_of(e.position)), 1)}));
    e.last_tick = state.time;
    state.next_entity_id = 51;
    state.level(surface).entities.push_back(std::move(e));
    world.open(state);
}

CIRCUIT_TEST("far mobs leave at once by the recorded distances") {
    using enum EntityKind;
    struct Row { EntityKind kind; double distance; bool stays; bool persistent = false; };
    constexpr Row rows[]{
        {zombie, 127., true}, {zombie, 129., false}, {zombie, 129., true, true}, {cod, 63., true}, {cod, 66., false},
        {bat, 60., true}, {bat, 129., false}, {squid, 60., true}, {squid, 129., false}, {glow_squid, 66., true},
        {dolphin, 66., true}, {axolotl, 66., true}, {iron_golem, 140., true}, {shulker, 60., true}, {villager, 60., true},
    };
    std::string wrong;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto& row : rows) {
        Transit trial(game);
        place_alone(trial, idle(row.kind, row.distance, row.persistent));
        const auto state = trial.advance({});
        if ((seen(state) != nullptr) != row.stays)
            wrong += std::format("\n{} {} at {}", game, circuit::gameplay::entity_kind_name(row.kind), row.distance);
    }
    require(wrong.empty(), wrong);
}

CIRCUIT_TEST("idle mobs of each kind may leave or stay for good") {
    using enum EntityKind;
    // At 60 blocks in the dark with the AI on (despawnC, despawnD).
    struct Row { EntityKind kind; bool leaves; };
    constexpr Row rows[]{{bat, true}, {squid, true}, {glow_squid, true}, {dolphin, true}, {axolotl, true},
                         {elder_guardian, true}, {guardian, true}, {witch, true}, {vex, true}, {giant, true},
                         {iron_golem, false}, {shulker, false}, {turtle, false}, {strider, false}, {allay, false}};
    std::string wrong;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const auto& row : rows) {
        Transit trial(game);
        auto body = idle(row.kind, 60.);
        body.hostile_mob().no_ai = false;
        place_alone(trial, body);
        for (int turn = 0; turn < 5; ++turn) trial.advance({});
        const auto state = trial.advance({});
        const auto* e = seen(state);
        if (!e || (e->hostile_mob().activity.idle_ticks > 0) != row.leaves)
            wrong += std::format("\n{} {}", game, circuit::gameplay::entity_kind_name(row.kind));
    }
    require(wrong.empty(), wrong);
}

CIRCUIT_TEST("a cat and an ocelot stay for 2400 turns before they may leave") {
    // Of 40 strays none left before turn 2400 on both official servers, and
    // the first ones right after it (despawnH): the idle clock has run by then.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto kind : {EntityKind::cat, EntityKind::ocelot}) {
        Transit trial(game);
        auto body = idle(kind, 60.);
        body.tick_count = 2398;
        auto& mind = body.hostile_mob();
        mind.no_ai = false;
        mind.activity.idle_ticks = 601;
        // A state whose next draw removes the mob.
        for (std::uint64_t state = 0;; ++state)
            if (auto random = circuit::gameplay::LevelRandom::from_state(state); !random.next_int(800)) {
                body.own_random = state;
                break;
            }
        place_alone(trial, body);
        require(seen(trial.advance({})) && seen(trial.advance({})), "not before turn 2400");
        require(!seen(trial.advance({})), "gone in the turn after");
    }
}
} // namespace
