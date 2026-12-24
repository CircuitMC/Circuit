// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/hostile.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "rule_stub.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <bitset>

namespace {
using namespace circuit::test;
using namespace circuit::gameplay;

class DespawnWorld final : public circuit::test::rules::RuleStub {
public:
    using RuleStub::RuleStub;
    std::uint8_t lamps{}, sunlight{}, darken{};
    std::vector<Presence> viewers{{{99, 201}, {40.5, -60., .5}}};
    std::vector<Presence> presences() override { return viewers; }
    std::uint8_t block_light(BlockPos p) override {
        require(p == BlockPos{0, -60, 0}, "sample at the feet");
        return lamps;
    }
    std::uint8_t sky_light(BlockPos p) override {
        require(p == BlockPos{0, -60, 0}, "sample sky at the feet");
        return sunlight;
    }
    Sky sky() override { return {18000, darken, false}; }
};

CIRCUIT_TEST("monster spawning advances the shared hostile idle clock in block light and darkened sky") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DespawnWorld world(**BundleRegistry::select_for_replay(game, portal_rules));
        for (auto kind : {EntityKind::zombie, EntityKind::drowned, EntityKind::endermite}) {
            Entity actor{kind};
            actor.position = {.5, -60., .5};
            actor.seeded = true;
            actor.own_random = LevelRandom(0).state();
            auto& activity = actor.zombie_family() ? actor.zombie().activity : actor.endermite().activity;
            circuit::gameplay::detail::HostileProfile profile{};
            const auto advance = [&](int steps) {
                for (int i = 0; i < steps; ++i)
                    require(circuit::gameplay::detail::sense_hostile(world, actor, profile), "survives the grace interval");
            };
            const auto trial = [&](bool frozen, int block, int sky, int darken, int turns, int expected) {
                profile.no_ai = frozen;
                activity.idle_ticks = 0;
                world.lamps = block;
                world.sunlight = sky;
                world.darken = darken;
                advance(turns);
                require(activity.idle_ticks == expected && actor.own_random == LevelRandom(0).state(),
                        "exact clock without a premature random draw");
            };
            trial(false, 0, 0, 0, 600, 600);
            trial(false, 12, 0, 0, 600, 600);
            trial(false, 13, 0, 0, 200, 600);
            trial(false, 0, 15, 3, 600, 600);
            trial(false, 0, 15, 2, 200, 600);
            trial(true, 0, 0, 0, 1200, 0);
            trial(true, 15, 0, 0, 300, 600);
            profile.persistent = true;
            advance(1);
            require(!activity.idle_ticks, "persistent actor");
        }
    }
}

CIRCUIT_TEST("monster spawning uses a private one in 800 trial beyond the grace interval") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DespawnWorld world(**BundleRegistry::select_for_replay(game, portal_rules));
        Entity actor{EntityKind::zombie};
        actor.position = {.5, -60., .5};
        actor.seeded = true;
        auto& idle = actor.zombie().activity.idle_ticks;
        std::bitset<800> observed;
        int removals{};
        for (std::uint64_t state = 0; state < 100000 && !observed.all(); ++state) {
            auto expected = LevelRandom::from_state(state);
            const auto draw = expected.next_int(800);
            if (observed[draw]) continue;
            observed[draw] = true;
            idle = 600;
            actor.own_random = state;
            const bool keep = circuit::gameplay::detail::sense_hostile(world, actor, {});
            require(keep == (draw != 0) && idle == 601 && actor.own_random == expected.state(), "private single draw");
            removals += !keep;
        }
        require(observed.all() && removals == 1, "only one of 800 outcomes removes the actor");
        actor.own_random = 0;
        world.viewers[0].position.x = 32.5;
        require(circuit::gameplay::detail::sense_hostile(world, actor, {}) && !actor.own_random, "exactly 32 blocks");
        world.viewers[0].position.x -= .0001;
        require(circuit::gameplay::detail::sense_hostile(world, actor, {}) && !idle, "inside 32 resets the clock");
        world.viewers[0].position.x = 32.5001;
        idle = 600;
        require(!circuit::gameplay::detail::sense_hostile(world, actor, {}), "just beyond 32 can despawn");
    }
}

CIRCUIT_TEST("monster spawning keeps elapsed time at exactly 32 blocks and during spectator-only turns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DespawnWorld world(**BundleRegistry::select_for_replay(game, portal_rules));
        Entity actor{EntityKind::zombie};
        actor.position = {.5, -60., .5};
        actor.seeded = true;
        actor.own_random = 0;
        auto& observer = world.viewers.front();
        auto& elapsed = actor.zombie().activity.idle_ticks;
        const auto eligible = [&] { return circuit::gameplay::detail::sense_hostile(world, actor, {}); };
        for (bool spectator : {false, true}) {
            observer.spectator = spectator;
            observer.position.x = spectator ? 40.5 : 32.5;
            elapsed = 0;
            actor.own_random = 0;
            for (int i = 0; i < 700; ++i) require(eligible(), "no one beyond 32 to trigger a trial");
            require(elapsed == 601 && !actor.own_random, "age without a random trial");
            observer.spectator = false;
            observer.position.x = 39.5;
            require(!eligible(), "the first eligible turn uses the existing clock");
        }
    }
}

CIRCUIT_TEST("each kind advances its idle clock as on the official servers") {
    // Recordings despawnC to despawnG: with 3 per turn the first of 100 mobs
    // left after 200 ticks, with 2 after 300 and with 1 after 600.
    using enum EntityKind;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        DespawnWorld world(**BundleRegistry::select_for_replay(game, portal_rules));
        const auto steps = [&](EntityKind kind, bool frozen, bool lit) {
            Entity actor{kind};
            actor.position = {.5, -60., .5};
            actor.seeded = true;
            world.lamps = lit ? 15 : 0;
            world.sunlight = world.darken = 0;
            circuit::gameplay::detail::HostileProfile profile{};
            profile.no_ai = frozen;
            require(circuit::gameplay::detail::sense_hostile(world, actor, profile), "not yet due");
            const auto& activity = actor.undead_family() ? actor.undead().activity : actor.hostile_mob().activity;
            return static_cast<int>(activity.idle_ticks);
        };
        for (auto kind : {witch, pillager, vindicator, evoker, illusioner, ravager, vex, blaze})
            require(steps(kind, false, false) == 3 && steps(kind, true, false) == 2 && steps(kind, false, true) == 3 &&
                    steps(kind, true, true) == 2, std::format("{} always hurries", circuit::gameplay::entity_kind_name(kind)));
        for (auto kind : {bat, squid, glow_squid, dolphin, axolotl, ghast, slime, magma_cube, hoglin})
            require(steps(kind, false, false) == 1 && steps(kind, false, true) == 1,
                    std::format("{} ignores the light", circuit::gameplay::entity_kind_name(kind)));
        for (auto kind : {husk, enderman, creeper, spider, silverfish, breeze, guardian, elder_guardian, piglin, zoglin, creaking})
            require(steps(kind, false, false) == 1 && steps(kind, false, true) == 3 && steps(kind, true, true) == 2 &&
                    !steps(kind, true, false),
                    std::format("{} hurries in the light", circuit::gameplay::entity_kind_name(kind)));
    }
}
} // namespace
