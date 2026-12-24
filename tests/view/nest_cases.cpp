// SPDX-License-Identifier: AGPL-3.0-only
#include "scene_fixture.hpp"

// Blocks that release creatures, seen by a player next to them.
namespace circuit::test::scene {
namespace {
constexpr BlockPos nest{3, 0, 3};

// Brings the pending turn of a cell forward.
void hasten(Scene& h, BlockPos pos) {
    h.rewrite([&](WorldDump& state) {
        const auto it = std::ranges::find(state.levels.at(0).ticks, pos, [](const auto& t) { return t.tick.pos; });
        require(it != state.levels.at(0).ticks.end(), "the egg waits for its turn");
        it->tick.due = state.time + 1;
    });
    h.tick();
}

CIRCUIT_TEST("a sniffer egg cracks twice and hatches in front of a player") {
    for (auto version : releases) {
        Scene h(version);
        h.tick({h.cell(nest, "sniffer_egg")});
        h.drain();
        for (int stage = 0; stage < 2; ++stage) {
            hasten(h, nest);
            const auto seen = h.look();
            require(seen.heard("minecraft:block.sniffer_egg.crack") == 1 && seen.born.empty(), "one crack each time");
        }
        hasten(h, nest);
        const auto seen = h.look();
        require(seen.heard("minecraft:block.sniffer_egg.hatch") == 1 && seen.born.size() == 1 &&
                h.bodies(EntityKind::sniffer).size() == 1, "one hatchling and its sound");
        for (int i = 0; i < 3; ++i) h.tick();
    }
}

CIRCUIT_TEST("frogspawn hatches in front of a player") {
    for (auto version : releases) {
        Scene h(version);
        h.tick({place({3, -1, 3}, blocks::water_source()), h.cell(nest, "frogspawn")});
        h.drain();
        hasten(h, nest);
        const auto seen = h.look();
        const auto young = h.bodies(EntityKind::tadpole).size();
        require(seen.heard("minecraft:block.frogspawn.hatch") == 1 && young >= 2 && young <= 5 &&
                seen.born.size() == young, "every tadpole arrives with one sound");
        for (int i = 0; i < 3; ++i) h.tick();
    }
}

CIRCUIT_TEST("a turtle egg cracks and hatches on random ticks in front of a player") {
    for (auto version : releases) {
        Scene h(version);
        h.tick({SetDayTime{21500}, h.cell({3, -2, 3}, "stone"), h.cell({3, -1, 3}, "sand"), h.cell(nest, "turtle_egg[eggs=2,hatch=0]"),
                SetGameRule{"randomTickSpeed", 1000}});
        int cracks{}, hatches{};
        std::size_t born{};
        for (int i = 0; i < 400 && !hatches; ++i) {
            h.tick();
            const auto seen = h.look();
            cracks += seen.heard("minecraft:entity.turtle.egg_crack");
            hatches += seen.heard("minecraft:entity.turtle.egg_hatch");
            born += seen.born.size();
        }
        require(cracks == 2 && hatches == 1 && born == 2 && h.bodies(EntityKind::turtle).size() == 2,
                std::format("two cracks, then both young: {} {} {}", cracks, hatches, born));
    }
}

SetBlock cage(const Scene& h, std::string_view creature) {
    trial::Config config;
    trial::Spawn spawn;
    spawn.id = creature;
    config.range = 1;
    config.interval = 20;
    config.potentials = {{spawn}};
    trial::Spawner s;
    s.normal = s.ominous = config;
    const auto id = registry::find_block(h.bundle.schema.content_release, "trial_spawner").value();
    SetBlock set{nest, BlockState::registered(registry::block(id).default_state).raw(), {}, true};
    set.trial = trial::Record(s);
    return set;
}

CIRCUIT_TEST("a trial spawner releases its creatures in front of the player who woke it") {
    for (auto version : releases) for (auto creature : {"minecraft:zombie", "minecraft:slime", "minecraft:silverfish", "minecraft:breeze"}) {
        Scene h(version, 0);
        h.tick({SetGameRule{"doMobSpawning", 1}, cage(h, creature)});
        h.drain();
        Scene::Seen seen;
        for (int i = 0; i < 200 && !std::ranges::count(seen.effects, 3012); ++i) {
            h.tick();
            seen = h.look();
        }
        const auto add = std::ranges::find(seen.order, h.packet("add_entity"));
        const auto effect = std::ranges::find(seen.order, h.packet("level_event"));
        require(seen.born.size() == 1 && std::ranges::count(seen.effects, 3011) == 1 &&
                std::ranges::count(seen.effects, 3012) == 1 && add < effect && !std::ranges::count(seen.effects, 2004),
                "one creature, then the two effects of the spawner: " + std::string(creature) + seen.text());
        for (int i = 0; i < 3; ++i) h.tick();
    }
}

CIRCUIT_TEST("a bee leaves its hive in front of a player") {
    for (auto version : releases) for (auto block : {"bee_nest", "beehive"}) {
        Scene h(version);
        apiary::Hive home;
        home.bees.emplace_back().ticks = 700;
        auto body = h.cell(nest, block);
        contracts::get<SetBlock>(body).hive = apiary::Record(home);
        h.tick({SetDayTime{6000}, body});
        h.tick();
        const auto seen = h.look();
        require(seen.born.size() == 1 && seen.heard("minecraft:block.beehive.exit") == 1 &&
                h.bodies(EntityKind::bee).size() == 1, "the bee and the sound of the hive");
        for (int i = 0; i < 3; ++i) h.tick();
    }
}

// A creaking heart between two logs, at night, and the creature it called.
Entity awaken(Scene& h) {
    h.tick({SetDayTime{18000}, SetGameRule{"doMobSpawning", 1}, h.cell({4, 0, 4}, "pale_oak_log"),
            h.cell({4, 2, 4}, "pale_oak_log"), h.cell({4, 1, 4}, "creaking_heart[axis=y]")});
    h.drain();
    for (int i = 0; i < 100 && h.bodies(EntityKind::creaking).empty(); ++i) h.tick();
    const auto all = h.bodies(EntityKind::creaking);
    require(all.size() == 1, "the heart calls one creaking");
    return all.front();
}

CIRCUIT_TEST("a creaking heart calls its creaking in front of a player") {
    for (auto version : releases) {
        Scene h(version, 0);
        const auto body = awaken(h);
        const auto seen = h.look();
        require(seen.born.size() == 1 && seen.heard("minecraft:block.creaking_heart.spawn") == 1, "the creature and the heart's sound");
        require(body.mob().health > 0, "it lives");
        for (int i = 0; i < 3; ++i) h.tick();
    }
}
} // namespace
} // namespace circuit::test::scene
