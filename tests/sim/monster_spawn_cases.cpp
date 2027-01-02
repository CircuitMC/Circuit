// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/monster_spawn.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto level = DimensionId::overworld;
constexpr PlayerKey observer{41, 808};
constexpr PlayerPresence nearby{observer, {.5, -63., .5}};
constexpr std::array monsters_with_idle_clocks{EntityKind::zombie, EntityKind::drowned, EntityKind::endermite,
                                               EntityKind::skeleton, EntityKind::stray, EntityKind::bogged,
                                               EntityKind::creeper, EntityKind::spider, EntityKind::cave_spider};

auto& activity(auto& body) {
    if (body.spider_or_creeper()) return body.hostile_mob().activity;
    return body.undead_family() ? body.undead().activity : body.endermite().activity;
}

struct Night {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Night(std::string_view game) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        options.overworld_floor_y = -64;
        options.overworld_spawn = {0, -64, 0};
    }
    void water(std::string biome, std::int32_t sea) {
        options.overworld_floor_y.reset();
        options.flat_biome = std::move(biome);
        const std::array names{std::string("minecraft:stone"), std::string("minecraft:water")};
        options.terrain = Terrain::create(bundle, 41, names, [](ChunkPos) {
            Terrain::Cells cells(384 * 256);
            std::fill_n(cells.begin(), 256, 1);
            std::fill_n(cells.begin() + 256, 512, 2);
            return cells;
        }, {}, sea).value();
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "restored terrain, decisions and actors");
    }
    WorldDump step(std::vector<CommandBody> input = {}) {
        const auto commands = admit(std::move(input));
        strict->advance(commands);
        oracle->advance(commands);
        const auto state = strict->dump();
        const auto reference = oracle->dump();
        require(state == reference && digest(state) == digest(reference) &&
                strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "same actors, random draws, visibility and dirty state");
        return state;
    }
    WorldDump prepared(std::int64_t seed) {
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{155, 280};
        initial.next_entity_id = 1;
        initial.spawn_monsters = true;
        open(initial);
        auto state = step({ticket(11, {3, 0}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doDaylightCycle", 0},
                           SetGameRule{"doWeatherCycle", 0}, SetDayTime{18000}, SetDifficulty{2},
                           SetGameRule{"doMobSpawning", 0}, nearby});
        require(state.overworld().entities.empty(), "no births before activation");
        state.level(level).random = LevelRandom(seed).state();
        return state;
    }
    WorldDump activate(const WorldDump& state) {
        open(state);
        return step({SetGameRule{"doMobSpawning", 1}});
    }
};

CIRCUIT_TEST("wandering traders use their own overworld clock in peaceful difficulty") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        auto start = scene.prepared(38);
        start.difficulty = 0;
        start.traders.interval = 1;
        scene.open(start);
        const auto still = scene.step();
        require(still.traders == start.traders,"disabled mob spawning suspends the minute");
        const auto off = scene.step({SetGameRule{"doMobSpawning",1},SetGameRule{"doTraderSpawning",0}});
        require(off.traders == start.traders,"trader rule independently suspends the minute");
        const auto active = scene.step({SetGameRule{"doTraderSpawning",1}});
        require(active.traders.delay == 22800 && active.traders.chance == 25 && active.traders.interval == 1200,
                "one minute even on peaceful");
        auto due = active;
        due.traders.delay = 1200;
        due.traders.interval = 1;
        due.traders.chance = 0;
        scene.open(due);
        const auto missed = scene.step();
        require(missed.traders.delay == 0 && missed.traders.chance == 25 && missed.traders.interval == 1200 &&
                missed.overworld().entities.empty(),"failed visit advances the chance and closes the day");
        scene.open(due);
        require(scene.step() == missed,"reopening the last tick makes one decision");
    }
}

CIRCUIT_TEST("insomnia uses elapsed rest, the special spawn rule and the saved overworld timer") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        (void)scene.prepared(521);
        auto start = scene.step({ticket(12, {0, 0}, 1), SetDayTime{1554000}, SetDifficulty{3},
                                 PlayerMode{observer, 0}});
        start.insomnia_delay = 1;
        auto count = [](const WorldDump& state) {
            return std::ranges::count(state.overworld().entities, EntityKind::phantom, &Entity::kind);
        };
        require(!count(scene.activate(start)), "rested player");
        require(start.players.front().statistics.set(scene.bundle.protocol, StatisticKind::custom,
                "minecraft:time_since_rest", 1000000000), "long waking period");
        scene.open(start);
        const auto paused = scene.step({SetGameRule{"doInsomnia", 0}, SetGameRule{"doMobSpawning", 1}});
        require(!count(paused) && paused.insomnia_delay == 1, "disabled rule suspends only the special clock");
        const auto night = scene.activate(start);
        require(count(night) >= 1 && count(night) <= 4 &&
                night.insomnia_delay >= 1200 && night.insomnia_delay <= 2380,
                "one airborne group independently of ordinary packs");
        require(scene.activate(start) == night, "same special spawn stream after restore");
    }
}

CIRCUIT_TEST("a village is besieged at midnight from one side, once a night") {
    // Recorded on both official servers (siegeA, siegeB; 11 to 20 zombies in
    // a siege), minecraft.wiki "Zombie siege". The biome has no
    // monsters of its own, so every zombie belongs to a siege.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        scene.options.overworld_floor_y = 63;
        scene.options.overworld_spawn = {0, 64, 0};
        scene.options.flat_biome = "minecraft:the_void";
        (void)scene.prepared(83);
        constexpr BlockPos bed{0, 64, 4};
        auto state = scene.step({ticket(12, {0, 0}, 5), PlayerPresence{observer, {.5, 64., .5}},
                                 SetGameRule{"doInsomnia", 0}, SetGameRule{"doPatrolSpawning", 0},
                                 SetGameRule{"doTraderSpawning", 0}});
        state = scene.step({place(bed.relative(Direction::north), registry_block("red_bed", {{"facing", "south"}, {"occupied", "false"}, {"part", "foot"}})),
                            place(bed, registry_block("red_bed", {{"facing", "south"}, {"occupied", "false"}, {"part", "head"}}))});
        require(state_at(state, bed, level) != blocks::air(), "a whole bed");
        auto& host = state.level(level).entities.emplace_back(EntityKind::villager);
        host.position = {.5, 64., 6.5};
        host.assign_spawn_id({state.next_entity_id++});
        host.uuid = {12, host.id.value};
        host.seeded = true;
        host.own_random = LevelRandom(773).state();
        host.on_ground = true;
        host.last_tick = state.time;
        host.edit_resident().home = VillageSite{level, bed};
        host.mob().no_ai = host.mob().persistent = true;
        scene.open(state);
        scene.step({SetGameRule{"doMobSpawning", 1}});
        int nights{};
        while (state.siege.stage != circuit::gameplay::SiegeState::Stage::begun) {
            require(++nights < 150, "one night in ten");
            state = scene.step({SetDayTime{1000}});
            require(state.siege == circuit::gameplay::SiegeState{}, "no siege by day");
            state = scene.step({SetDayTime{18000}});
        }
        const auto spot = state.siege.spot;
        const auto away = std::hypot(spot.x, spot.z);
        require(away > 30.5 && away < 33.5, std::format("32 blocks from the player: {} {} {} after {} nights", spot.x, spot.y, spot.z, nights));
        require(state.siege.left == 19 && state.siege.delay == 2, "the first attempt comes at once");
        std::size_t zombies{};
        for (int turn = 0; turn < 60; ++turn) {
            if (turn) state = scene.step(turn == 30 ? std::vector<CommandBody>{SetDayTime{19000}} : std::vector<CommandBody>{});
            const auto births = of_kind(scene.strict->trace(), TraceKind::entity_spawned).size();
            require(births <= (turn % 3 ? 0u : 1u), "at most one every third tick");
            zombies += births;
            for (const auto& e : state.overworld().entities) {
                if (e.kind != EntityKind::zombie || !births || e.id.value + 1 != state.next_entity_id) continue;
                require(std::abs(e.position.x - spot.x) <= 9. && std::abs(e.position.z - spot.z) <= 9., "around the spot");
                require(!e.undead().persistent, "ordinary zombies");
            }
            if (turn == 7) scene.open(state);
        }
        require(zombies >= 11 && zombies <= 20 && state.siege == circuit::gameplay::SiegeState{.stage = circuit::gameplay::SiegeState::Stage::begun},
                std::format("{} zombies in twenty attempts", zombies));
        for (int turn = 0; turn < 40; ++turn)
            require(scene.step({SetDayTime{18000}}).siege == state.siege, "one siege until daylight");
        require(scene.step({SetDayTime{1000}}).siege == circuit::gameplay::SiegeState{}, "the next night is open again");
        // Decided, but nobody is in a village until the bed is back.
        state = scene.step({place(bed, blocks::air()), SetDayTime{19000}});
        state.siege = {.stage = circuit::gameplay::SiegeState::Stage::decided};
        scene.open(state);
        for (int turn = 0; turn < 5; ++turn) require(scene.step().siege == state.siege, "it waits for a village");
        require(scene.step({SetDifficulty{0}}).siege == circuit::gameplay::SiegeState{}, "peaceful cancels it");
    }
}

CIRCUIT_TEST("monster spawning fills one player's area to the recorded cap and distances") {
    // Recorded on both official servers (naturalB): one player on a dark
    // plain reached 71 and 75 monsters within 40 ticks and never more than 76.
    // The 499 births were 24.04 to 127.9 blocks away and centered on a block.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        scene.options.overworld_floor_y = 63;
        scene.options.overworld_spawn = {0, 64, 0};
        scene.open(scene.prepared(83));
        // The other cases compare both engines. Here one of them is enough.
        const auto step = [&](std::vector<CommandBody> input = {}) { scene.strict->advance(scene.admit(std::move(input))); };
        step({ticket(12, {0, 0}, 9), PlayerPresence{observer, {.5, 64., .5}}});
        step();
        step({SetGameRule{"doMobSpawning", 1}});
        std::size_t births = 0;
        std::uint64_t newest = 0;
        for (int turn = 0; turn < 50; ++turn) {
            step();
            const auto state = scene.strict->dump();
            for (const auto& e : state.overworld().entities) {
                if (e.id.value <= newest) continue;
                ++births;
                const auto dx = e.position.x - .5, dy = e.position.y - 64., dz = e.position.z - .5;
                const auto away = std::sqrt(dx * dx + dy * dy + dz * dz);
                require(away >= 23.9 && away <= 128.1, "born out of sight and within reach");
            }
            if (!state.overworld().entities.empty()) newest = state.next_entity_id - 1;
            if (turn == 4) require(newest && state.overworld().entities.size() < 40, "a few packs per tick");
        }
        for (int turn = 0; turn < 20; ++turn) step();
        const auto state = scene.strict->dump();
        const auto count = state.overworld().entities.size();
        require(births >= 70 && count >= 65 && count <= 76, std::format("{} monsters after {} births", count, births));
    }
}

CIRCUIT_TEST("land animals appear in packs every 400 ticks up to the recorded cap") {
    // Recorded on both official servers (naturalC, naturalD): one player on a
    // grass plain at noon. Births came only in every 400th tick, in packs of
    // at most four, and stopped at 12 animals, the first count above the cap
    // of 10. With the animals removed after each cycle, a cycle gave 0 to 12.
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        scene.options.overworld_floor_y.reset();
        scene.options.flat_layers = {{"minecraft:stone", 127}, {"minecraft:grass_block", 1}};
        scene.options.overworld_spawn = {0, 64, 0};
        scene.options.native_plains_habitat = true;
        WorldDump empty;
        empty.entity_namespace = circuit::entity::Uuid{155, 281};
        empty.next_entity_id = 1;
        empty.spawn_monsters = true;
        empty.time = 390;
        scene.strict = rt::strict_engine_factory()(scene.bundle, 41, scene.options, &empty);
        std::uint64_t time = empty.time;
        std::size_t total = 0;
        const auto step = [&](std::vector<CommandBody> input = {}) {
            scene.strict->advance(scene.admit(std::move(input)));
            ++time;
            const auto births = of_kind(scene.strict->trace(), TraceKind::entity_spawned).size();
            require(!births || (time % 400 == 0 && births <= 13 && total < 10), "a due tick with room below the cap");
            if (!births) return;
            const auto world = scene.strict->dump();
            for (const auto& e : world.overworld().entities) {
                if (e.id.value <= total) continue;
                const auto dx = e.position.x - .5, dz = e.position.z - .5;
                const auto away = std::sqrt(dx * dx + dz * dz);
                require(e.position.y == 64. && away >= 24. && away <= 128., "on the grass, out of sight and within reach");
            }
            total += births;
        };
        step({ticket(12, {0, 0}, 9), PlayerPresence{observer, {.5, 64., .5}}, SetDayTime{6000}, SetDifficulty{0},
              SetGameRule{"randomTickSpeed", 0}});
        while (time < 4001) step();
        require(scene.strict->dump().time == time, "one tick per step");
        require(total >= 10 && total <= 13, std::format("{} animals", total));
    }
}

CIRCUIT_TEST("monster spawning starts a zombie pack at night and preserves replay through cold activation") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        // The seeds in this file only select an outcome of the full species
        // table: this one gives a single species, a full pack.
        scene.options.flat_biome = "minecraft:swamp";
        const auto start = scene.prepared(140);
        auto legacy = start;
        legacy.spawn_monsters = false;
        const auto control = scene.activate(legacy);
        require(control.next_entity_id == 1, "old history has no monster draw");
        scene.open(start);
        const auto off = scene.step();
        require(off.next_entity_id == 1 && off.overworld().random == control.overworld().random, "disabled rule draws nothing");
        const auto live = scene.activate(start);
        const auto& group = live.overworld().entities;
        require(group.size() == 4 && live.next_entity_id == group.size() + 1 &&
                live.overworld().chunks.size() == start.overworld().chunks.size(), "single active source and no implicit generation");
        require(of_kind(scene.strict->trace(), TraceKind::entity_spawned).size() == group.size(), "one announcement per birth");
        const auto first = scene.strict->appearance(level, group.front().id);
        require(first && first->position == Vec3{62.5, -63., 8.5}, "first triangular offset from the saved stream");
        for (const auto& actor : group) {
            require(actor.kind == EntityKind::zombie && actor.uuid != circuit::entity::Uuid{} && actor.seeded &&
                    actor.zombie().baby == first->zombie().baby && !actor.zombie().persistent,
                    "one age choice per pack, individual identities and random streams");
        }
        const auto after = scene.step();
        require(scene.activate(start) == live, "creation replays exactly after a cold open");
        scene.open(live);
        require(scene.step() == after, "continuation after a live birth");
    }
}

CIRCUIT_TEST("monster spawning fills the old gaps with active creepers and resumes a mixed group") {
    using enum EntityKind;
    struct Trial {
        const char* biome;
        int seed;
        std::vector<EntityKind> kinds;
        std::vector<Vec3> positions;
    };
    // Each extra attempt after the first eligible mob advances the same
    // level stream, including a creeper attempt that fails the light test.
    const Trial cases[]{
        {"minecraft:plains", 32, {zombie}, {{58.5, -63., 10.5}}},
        {"minecraft:plains", 223, {zombie, zombie, creeper},
         {{61.5, -63., 3.5}, {61.5, -63., 1.5}, {58.5, -63., 8.5}}},
        {"minecraft:snowy_plains", 424, {creeper, creeper, creeper, creeper},
         {{52.5, -63., 3.5}, {51.5, -63., 1.5}, {50.5, -63., 1.5}, {62.5, -63., 3.5}}},
        {"minecraft:plains", 106, {zombie, creeper, skeleton},
         {{62.5, -63., 4.5}, {59.5, -63., 5.5}, {55.5, -63., 9.5}}},
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto& trial : cases) {
            Night scene(game);
            scene.options.flat_biome = trial.biome;
            const auto start = scene.prepared(trial.seed);
            const auto live = scene.activate(start);
            const auto& actors = live.overworld().entities;
            require(actors.size() == trial.kinds.size() && trial.kinds.size() == trial.positions.size() &&
                    live.next_entity_id == actors.size() + 1, "only successful attempts allocate IDs");
            require(of_kind(scene.strict->trace(), TraceKind::entity_spawned).size() == actors.size(),
                    "one creation per successful attempt");
            for (std::size_t i = 0; i < actors.size(); ++i) {
                const auto& e = actors[i];
                const auto initial = scene.strict->appearance(level, e.id);
                require(initial && initial->position == trial.positions[i] && e.kind == trial.kinds[i] &&
                        e.kind == initial->kind && e.seeded && e.uuid != circuit::entity::Uuid{},
                        "kind, placement and retained private state");
                if (e.kind != creeper) continue;
                const auto& c = initial->creeper();
                require(c.health == 20.f && !c.no_ai && !c.no_gravity && !c.persistent && !c.powered &&
                        !c.ignited && !c.swell && c.fuse == 30 && c.explosion_radius == 3 && c.follow_bonus &&
                        c.yaw >= 0 && c.yaw <= 360 && c.head_yaw == c.yaw,
                        "prepared creepers have a heading, a follow modifier and an untouched fuse");
            }
            const auto after = scene.step();
            scene.open(live);
            require(scene.step() == after && scene.activate(start) == live, "mixed births and movement replay");
        }
    }
}

CIRCUIT_TEST("monster spawning prepares skeleton packs alongside zombies and resumes each saved stream") {
    struct Case {
        const char* biome;
        int seed;
        EntityKind archer;
        unsigned count;
        unsigned total;
        Vec3 first;
    };
    constexpr Case trials[]{
        {"minecraft:plains", 47, EntityKind::skeleton, 1, 2, {63.5, -63., 6.5}},
        {"minecraft:snowy_plains", 478, EntityKind::stray, 3, 3, {61.5, -63., .5}},
        {"minecraft:swamp", 889, EntityKind::bogged, 3, 4, {63.5, -63., 12.5}},
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto& trial : trials) {
            Night scene(game);
            scene.options.flat_biome = trial.biome;
            const auto start = scene.prepared(trial.seed);
            const auto live = scene.activate(start);
            const auto& group = live.overworld().entities;
            require(group.size() == trial.total, "all packs share a single source limit");
            unsigned count{};
            for (const auto& body : group) {
                require(body.seeded && body.uuid != circuit::entity::Uuid{} && !body.undead().persistent,
                        "each member carries its own identity and stream");
                const auto first = scene.strict->appearance(level, body.id);
                require(first && first->kind == body.kind, "matching birth snapshot");
                if (body.kind == EntityKind::zombie) {
                    if (trial.seed == 47) require(first->position == Vec3{52.5, -63., 4.5}, "first zombie");
                    continue;
                }
                require(body.kind == trial.archer && first->skeleton().loadout.get().equipment[0] == ItemStack{items::bow, 1},
                        "the biome selects an equipped archer");
                if (!count++) require(first->position == trial.first, "first archer location");
            }
            require(count == trial.count, "archer group size");
            const auto next = scene.step();
            scene.open(live);
            require(scene.step() == next && scene.activate(start) == live, "birth and subsequent turns replay");
        }
    }
}

CIRCUIT_TEST("monster spawning observes daylight, peaceful, spectators, departures, range and the shared population") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        const auto start = scene.prepared(32);
        for (const auto& gate : std::vector<CommandBody>{SetDayTime{6000}, SetDifficulty{0},
                 PlayerPresence{observer, nearby.position, true}, PlayerPresence{observer, nearby.position, false, false},
                 PlayerPresence{observer, {56.5, -63., 8.5}}, PlayerPresence{observer, {-100., -63., .5}}}) {
            scene.open(start);
            require(scene.step({gate, SetGameRule{"doMobSpawning", 1}}).next_entity_id == 1, "same-tick gate");
        }
        scene.options.overworld_spawn = {56, -64, 8};
        require(scene.activate(start).next_entity_id == 1, "spawn exclusion");
        scene.options.overworld_spawn = {0, -64, 0};
        auto capped = start;
        for (int i = 0; i < 70; ++i) {
            auto& actor = capped.level(level).entities.emplace_back(i % 2 ? EntityKind::drowned : EntityKind::zombie);
            actor.assign_spawn_id({capped.next_entity_id++});
            actor.uuid = {912, actor.id.value};
            actor.seeded = true;
            actor.own_random = 391 + i;
            actor.position = {48.5 + i % 14, -63., .5 + i / 14};
            actor.zombie().no_ai = true;
            actor.zombie().no_gravity = true;
        }
        require(scene.activate(capped).next_entity_id == 71, "the cap is shared by both kinds and counts NoAI");
        capped.level(level).entities.back().zombie().persistent = true;
        require(scene.activate(capped).next_entity_id > 71, "one persistent actor opens a new pack");
    }
}

CIRCUIT_TEST("monster spawning places drowned in two water layers and honors custom sea levels") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        for (auto [biome, seed] : {std::pair{"minecraft:river", 3555}, {"minecraft:ocean", 168886},
                                   {"minecraft:dripstone_caves", 18374}}) {
            scene.water(biome, -63);
            const auto start = scene.prepared(seed);
            const auto flat = scene.activate(start);
            const bool river = scene.options.flat_biome == "minecraft:river";
            require((flat.next_entity_id > 1) == river, "only the river permits shallow sea-level settings");
            scene.water(biome, -56);
            const auto custom = scene.activate(start);
            const auto& actors = custom.overworld().entities;
            require(!actors.empty() && actors.front().kind == EntityKind::drowned, "water site in the selected biome");
            const auto birth = scene.strict->appearance(level, actors.front().id);
            require(birth && birth->position.y == -62 && birth->seeded, "feet occupy the second layer");
            require(scene.activate(start) == custom, "cold water spawn replays without an extra choice");
            if (!river) {
                scene.water(biome, -57);
                require(scene.activate(start).next_entity_id == 1, "exactly five below sea level is too high");
            }
        }
    }
}

CIRCUIT_TEST("monster spawning never interprets a missing first daylight sample as darkness") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{155, 280};
        initial.next_entity_id = 1;
        initial.spawn_monsters = true;
        initial.difficulty = 2;
        initial.day_time = 6000;
        scene.options.level_random_seed = 32;
        scene.open(initial);
        const auto first = scene.step({ticket(11, {3, 0}, 0), SetGameRule{"randomTickSpeed", 0}, nearby});
        require(first.next_entity_id == 1 && first.overworld().entities.empty(), "fresh column in open daylight");
        require(scene.step().next_entity_id == 1, "known open sky");
        scene.open(first);
        require(scene.step().next_entity_id == 1, "restored daylight");
    }
}

CIRCUIT_TEST("monster spawning waits for previous light after neighbor loads, departures and cold reactivation") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        const auto origin = scene.prepared(32);
        scene.open(origin);
        // The level-31 ticket already brings a two-column border. Keep
        // only a level-33 center while the old neighborhood drops out.
        const AddTicket single{12, {3, 0}, 0, TicketType::unknown, 33};
        const auto border = scene.step({SetGameRule{"doMobSpawning", 1}, RemoveTicket{11}, single});
        require(border.next_entity_id == 1, "no simulated cells on the border");
        const auto sample = [&](WorldDump before, std::vector<CommandBody> commands) {
            before.level(level).random = LevelRandom(32).state();
            scene.open(before);
            return scene.step(std::move(commands));
        };
        const auto promoted = sample(border, {RemoveTicket{12}, ticket(11, {3, 0}, 0)});
        require(promoted.next_entity_id == 1, "newly lit neighbors after promotion");
        require(sample(promoted, {}).next_entity_id > 1, "stable neighborhood");
        const auto closed = sample(promoted, {RemoveTicket{11}});
        const auto returned = sample(closed, {ticket(11, {3, 0}, 0)});
        auto warming = returned;
        for (circuit::contracts::Tick step = 1; step < circuit::gameplay::reload_resume; ++step) {
            require(warming.next_entity_id == 1, "still waiting for resumed ticks");
            warming = sample(warming, {});
        }
        require(warming.next_entity_id == 1 && sample(warming, {}).next_entity_id > 1,
                "reactivation waits for light and the normal reload delay");
    }
}

CIRCUIT_TEST("monster spawning checks the entire light neighborhood including diagonal changes") {
    using circuit::gameplay::spawning::has_spawn_light;
    const auto all = [](ChunkPos) { return true; };
    for (const auto near : {ChunkPos{0, 1}, ChunkPos{1, 1}, ChunkPos{-1, -1}, ChunkPos{-1, 0}, ChunkPos{0, -1}}) {
        const auto missing = [&](ChunkPos c) { return c != near; };
        require(!has_spawn_light({}, missing, all), "new neighbor");
        require(!has_spawn_light({}, all, missing), "departed neighbor");
        require(has_spawn_light({}, missing, missing), "unchanged neighborhood");
    }
    require(!has_spawn_light({}, [](ChunkPos c) { return c != ChunkPos{}; }, all), "new center");
    require(has_spawn_light({}, all, [](ChunkPos c) { return c != ChunkPos{0, 2}; }), "outside the light solver");
}

CIRCUIT_TEST("monster spawning keeps the 128 block boundary in three dimensions and observes spectators") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        const auto start = scene.prepared(32);
        constexpr Vec3 at{56.5, -63., 8.5};
        for (auto kind : monsters_with_idle_clocks) {
            auto state = start;
            auto& body = state.level(level).entities.emplace_back(kind);
            body.position = at;
            body.assign_spawn_id({state.next_entity_id++});
            body.uuid = {291, body.id.value};
            body.seeded = true;
            body.own_random = 32;
            if (body.undead_family()) body.undead().no_ai = body.undead().no_gravity = true;
            else if (body.spider_or_creeper()) body.hostile_mob().no_ai = body.hostile_mob().no_gravity = true;
            else body.endermite().traits.no_ai = body.endermite().traits.no_gravity = true;
            const auto trial = [&](Vec3 where, bool spectator, bool keep) {
                scene.open(state);
                const auto result = scene.step({PlayerPresence{observer, where, spectator}});
                const auto removed = of_kind(scene.strict->trace(), TraceKind::entity_removed);
                if (keep) {
                    require(result.overworld().entities.size() == 1 && removed.empty(), "observer retains the actor");
                } else {
                    require(result.overworld().entities.empty() && removed.size() == 1 &&
                            removed.front().b == static_cast<unsigned>(RemovalReason::despawned), "one clean departure");
                }
            };
            trial({at.x - 128., at.y, at.z}, false, true);
            trial({at.x - 128.000001, at.y, at.z}, false, false);
            trial({at.x - 128., at.y, at.z + .0001}, false, false);
            trial({at.x, at.y + 128., at.z}, false, true);
            trial({at.x, at.y + 128.00001, at.z}, false, false);
            trial({at.x - 146., at.y, at.z}, true, true);
            if (body.undead_family()) body.undead().persistent = true;
            else if (body.spider_or_creeper()) body.hostile_mob().persistent = true;
            else body.endermite().traits.persistent = true;
            trial({at.x - 128.000001, at.y, at.z}, false, true);
        }
    }
}

CIRCUIT_TEST("monster spawning resumes a private despawn trial without consuming a level draw or making loot") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        const auto start = scene.prepared(32);
        for (auto kind : monsters_with_idle_clocks) {
            auto state = start;
            auto& body = state.level(level).entities.emplace_back(kind);
            body.position = {56.5, -63., 8.5};
            body.assign_spawn_id({state.next_entity_id++});
            body.uuid = {814, body.id.value};
            body.seeded = true;
            // The first next_int(800) from the saved all-zero state is zero.
            body.own_random = 0;
            // A drowned of 1.21.8 looks for turtle eggs in its first turn and
            // draws its next wait from the same stream.
            if (body.zombie_family()) body.egg_visit = {{}, 400, 0, EggVisit::Stage::waiting};
            activity(body).idle_ticks = 599;
            scene.open(state);
            const auto waiting = scene.step();
            const auto& actors = waiting.overworld().entities;
            require(actors.size() == 1 && activity(actors.front()).idle_ticks == 600 &&
                    !actors.front().own_random, "one more turn before eligibility");
            const auto gone = scene.step();
            require(gone.overworld().entities.empty() && gone.next_entity_id == waiting.next_entity_id &&
                    gone.overworld().random == waiting.overworld().random, "no loot or level draw");
            const auto events = of_kind(scene.strict->events(), TraceKind::entity_removed);
            require(events.size() == 1 && events.front().a == body.id.value &&
                    events.front().b == static_cast<unsigned>(RemovalReason::despawned), "visible despawn");
            scene.open(waiting);
            require(scene.step() == gone, "same removal from a restored clock and stream");
            scene.open(waiting);
            const auto within = scene.step({PlayerPresence{observer, {55.5, -63., 8.5}}});
            require(within.overworld().entities.size() == 1 &&
                    !activity(within.overworld().entities.front()).idle_ticks, "nearby player forestalls the trial");
        }
    }
}

CIRCUIT_TEST("monster spawning pauses hostile inactivity on a loaded border and resumes the same clock") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        auto initial = scene.prepared(32);
        auto& body = initial.level(level).entities.emplace_back(EntityKind::zombie);
        body.position = {56.5, -63., 8.5};
        body.assign_spawn_id({initial.next_entity_id++});
        body.uuid = {919, body.id.value};
        body.seeded = true;
        body.own_random = 0;
        body.zombie().activity.idle_ticks = 599;
        scene.open(initial);
        const AddTicket edge{12, {3, 0}, 0, TicketType::unknown, 33};
        const auto first = scene.step({RemoveTicket{11}, edge});
        require(first.overworld().entities.at(0).zombie().activity.idle_ticks == 599, "first border tick");
        const auto waiting = scene.step();
        require(waiting.overworld().entities.at(0) == first.overworld().entities.at(0), "no turn on the border");
        scene.open(waiting);
        const auto live = scene.step({RemoveTicket{12}, ticket(13, {3, 0}, 0)});
        const auto& resumed = live.overworld().entities.at(0);
        require(resumed.id == body.id && resumed.zombie().activity.idle_ticks == 600,
                "preserve runtime identity and elapsed turns across a simulation gap");
        require(scene.step().overworld().entities.empty(), "eligible on the next active turn");
    }
}

CIRCUIT_TEST("monster spawning resets the idle clock only when an unloaded body returns under a new ID") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Night scene(game);
        const auto start = scene.prepared(32);
        for (auto kind : monsters_with_idle_clocks) {
            auto state = start;
            auto& body = state.level(level).entities.emplace_back(kind);
            body.position = {56.5, -63., 8.5};
            body.assign_spawn_id({state.next_entity_id++});
            body.uuid = {919, body.id.value};
            body.seeded = true;
            body.own_random = 0;
            activity(body).idle_ticks = 599;
            scene.open(state);
            const auto cold = scene.step({RemoveTicket{11}});
            require(!scene.strict->entity(level, body.id) &&
                    activity(cold.overworld().entities.at(0)).idle_ticks == 599, "no turn or early reset");
            scene.open(cold);
            const auto pending = scene.step({ticket(13, {3, 0}, 0)});
            const auto& stored = pending.overworld().entities.at(0);
            require(stored.returns == pending.time + 1 && stored.id == body.id &&
                    activity(stored).idle_ticks == 599, "waiting for the new identity");
            const auto live = scene.step();
            const auto& resumed = live.overworld().entities.at(0);
            require(resumed.uuid == body.uuid && resumed.id != body.id && !resumed.tick_count &&
                    !activity(resumed).idle_ticks && !resumed.own_random, "fresh clock without a trial");
            scene.open(pending);
            require(scene.step() == live, "pending return survives native restoration");
            const auto first = scene.step();
            require(activity(first.overworld().entities.at(0)).idle_ticks == 1, "normal aging resumes");
        }
    }
}
} // namespace
