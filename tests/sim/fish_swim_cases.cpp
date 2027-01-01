// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <array>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto level = DimensionId::overworld;
constexpr PlayerKey watcher{41, 808};
constexpr std::array fish_kinds{EntityKind::cod, EntityKind::salmon, EntityKind::tropical_fish, EntityKind::pufferfish};

struct Pool {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Pool(std::string_view game, bool obstacle = false)
        : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        const std::array names{std::string("minecraft:stone"), std::string("minecraft:water")};
        options.terrain = Terrain::create(bundle, 41, names, [obstacle](ChunkPos) {
            Terrain::Cells cells(384 * 256);
            std::fill_n(cells.begin(), 256, 1);
            std::fill_n(cells.begin() + 256, 6 * 256, 2);
            if (obstacle) cells[2 * 256 + 8 * 16 + 6] = 1;
            return cells;
        }, {}, -57).value();
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "same tank and activity records after restoration");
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
                "same swimmers, movements, random draws and dirty state");
        return state;
    }
    WorldDump tank() {
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{155, 280};
        initial.next_entity_id = 1;
        open(initial);
        return step({ticket(11, {3, 0}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}});
    }
    static Entity& add(WorldDump& s, EntityKind kind, double x, double z = 8.5) {
        auto& e = s.level(level).entities.emplace_back(kind);
        e.position = {x, -62., z};
        e.assign_spawn_id({s.next_entity_id++});
        e.uuid = {368, e.id.value};
        e.seeded = true;
        e.own_random = LevelRandom(53).state();
        return e;
    }
};

CIRCUIT_TEST("fish activity turns away from nearby survival players and restores the selected path") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        const auto pool = scene.tank();
        for (const auto& [gap, mode] : {std::pair{6.99, 0}, {7., 0}, {8., 2}, {8.00001, 0}, {2., 1}}) {
            auto seed = pool;
            Pool::add(seed, EntityKind::cod, 56.5);
            scene.open(seed);
            const auto saved = scene.step({PlayerPresence{watcher, {56.5 - gap, -62., 8.5}},
                                           PlayerMode{watcher, static_cast<std::uint8_t>(mode), mode == 2}});
            require(saved.players.at(0).avatar->game_mode == mode, "avoidance checks the requested player mode");
            const auto& actor = saved.overworld().entities.at(0);
            const auto& path = actor.fish().activity;
            if (gap > 8. || mode == 1) {
                require(path.goal != FishGoal::flee, "distance and creative exclusions");
                continue;
            }
            const auto expected = gap < 7. ? .1225f : .14f;
            require(path.goal == FishGoal::flee && path.path_ticks && path.speed == expected, "speed boundary");
            const auto live = scene.step();
            scene.open(saved);
            require(scene.step() == live, "same second steering step and random state after restart");
        }
    }
}

CIRCUIT_TEST("fish activity follows a living older member of the same species and releases a missing leader") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        auto seed = scene.tank();
        for (std::size_t i = 0; i < fish_kinds.size(); ++i) {
            const auto z = 3.5 + i * 3.;
            Pool::add(seed, fish_kinds[i], 52.5, z);
            auto& member = Pool::add(seed, fish_kinds[i], 57.5, z);
            member.tick_count = 1;
            if (member.kind != EntityKind::pufferfish) member.fish().activity.school_delay = 1;
        }
        scene.open(seed);
        const auto current = scene.step();
        auto isolated = current;
        auto& fish = isolated.level(level).entities;
        for (std::size_t i = 0; i < fish_kinds.size(); ++i) {
            const auto& activity = fish[2 * i + 1].fish().activity;
            if (fish_kinds[i] == EntityKind::pufferfish) {
                require(!activity.leader.value && activity.goal != FishGoal::follow, "solitary pufferfish");
            } else {
                require(activity.leader == fish[2 * i].id && activity.goal == FishGoal::follow &&
                        fish[2 * i + 1].velocity.x < 0, "approach the matching leader");
            }
        }
        fish.erase(fish.begin());
        scene.open(isolated);
        const auto next = scene.step();
        const auto& activity = next.overworld().entities.front().fish().activity;
        require(!activity.leader.value && activity.goal != FishGoal::follow, "abandon the stale reference");
    }
}

CIRCUIT_TEST("fish activity plans around a dry cell and clears navigation only on a real column return") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game, true);
        auto seed = scene.tank();
        auto& e = Pool::add(seed, EntityKind::salmon, 52.5);
        e.fish().activity.goal = FishGoal::wander;
        e.fish().activity.target = {56, -62, 8};
        e.fish().activity.path_ticks = 80;
        scene.open(seed);
        const auto current = scene.step();
        const auto& path = current.overworld().entities.at(0).fish().activity;
        require(path.goal == FishGoal::wander && path.repath_ticks && path.waypoint != path.target &&
                path.waypoint != BlockPos{54, -62, 8}, "take a reachable neighbor before the stone");
        const auto cold = scene.step({RemoveTicket{11}});
        require(cold.overworld().entities.front().fish().activity == path, "unloading alone does not erase the clock");
        scene.open(cold);
        const auto pending = scene.step({ticket(12, {3, 0}, 0)});
        require(pending.overworld().entities.front().fish().activity == path, "retain the saved path until activation");
        const auto fresh = scene.step();
        const auto& resumed = fresh.overworld().entities.front();
        require(resumed.id != e.id && resumed.uuid == e.uuid && !resumed.fish().activity.present(),
                "a new loaded lifetime starts without a path");
    }
}

CIRCUIT_TEST("fish activity applies the 64-block distance to ordinary fish even with disabled AI") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        auto seed = scene.tank();
        Pool::add(seed, EntityKind::salmon, 56.5).fish().no_ai = true;
        Pool::add(seed, EntityKind::cod, 56.50001).fish().no_ai = true;
        Pool::add(seed, EntityKind::tropical_fish, 57.5).fish().persistent = true;
        Pool::add(seed, EntityKind::pufferfish, 58.5).fish().from_bucket = true;
        for (std::uint8_t mode : {0, 1, 2, 3}) {
            scene.open(seed);
            const auto next = scene.step({PlayerPresence{watcher, {-7.5, -62., 8.5}}, PlayerMode{watcher, mode, mode == 2}});
            require(next.players.at(0).avatar->game_mode == mode, "the observer has the requested player mode");
            const auto& actors = next.overworld().entities;
            require(std::ranges::all_of(actors, [](const auto& e) { return e.fish().speed_attribute; }),
                    "the movement attribute appears on active and NoAI fish alike");
            const auto gone = of_kind(scene.strict->events(), TraceKind::entity_removed);
            if (mode == 3) {
                require(actors.size() == 4 && gone.empty(), "a spectator is not a despawn reference");
            } else {
                require(actors.size() == 3 && actors.front().kind == EntityKind::salmon &&
                        actors[1].fish().persistent && actors.back().fish().from_bucket &&
                        gone.size() == 1 && gone[0].a == 2 &&
                        gone[0].b == static_cast<unsigned>(RemovalReason::despawned) && !gone[0].c,
                        "only the unprotected actor beyond the boundary leaves");
            }
        }
    }
}

CIRCUIT_TEST("fish activity restores the inactivity threshold and never rolls a nearby removal") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        const auto pool = scene.tank();
        for (const auto distance : {31.99999, 32., 32.00001, 60.}) {
            auto seed = pool;
            auto& e = Pool::add(seed, EntityKind::cod, 56.5);
            e.fish().idle_ticks = 600;
            e.own_random = 0; // This state draws zero on the first next_int(800).
            scene.open(seed);
            const auto saved = scene.step({PlayerPresence{watcher, {56.5 - distance, -62., 8.5}}, PlayerMode{watcher, 0}});
            const auto& actors = saved.overworld().entities;
            if (distance > 32.) {
                require(actors.empty() && saved.next_entity_id == seed.next_entity_id, "the first eligible removal has no drops");
            } else {
                require(actors.size() == 1 && actors[0].fish().idle_ticks == (distance < 32. ? 0 : 601),
                        "the exact boundary keeps the clock without a trial");
            }
        }
        auto seed = pool;
        auto& e = Pool::add(seed, EntityKind::salmon, 56.5);
        e.fish().idle_ticks = 599;
        e.own_random = 0;
        scene.open(seed);
        const auto held = scene.step({PlayerPresence{watcher, {.5, -62., 8.5}}, PlayerMode{watcher, 1}});
        require(held.overworld().entities.at(0).fish().idle_ticks == 600, "six hundred turns before the first trial");
        const auto live = scene.step();
        scene.open(held);
        require(scene.step() == live, "cold replay preserves the exact next draw");
    }
}


WorldDump spawning_pool(Pool& scene, std::string_view biome) {
    scene.options.flat_biome = biome;
    auto pool = scene.tank();
    pool.spawn_water_ambient = true;
    scene.open(pool);
    auto ready = scene.step({PlayerPresence{watcher, {.5, -62., 8.5}}, SetDifficulty{0}});
    ready.level(level).random = LevelRandom(6).state();
    return ready;
}

WorldDump enable_fish(Pool& scene, const WorldDump& state) {
    scene.open(state);
    return scene.step({SetGameRule{"doMobSpawning", 1}});
}

CIRCUIT_TEST("fish spawning keeps dry layer draws and sees a private section after an edit or restore") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        const auto wet = spawning_pool(scene, "minecraft:lush_caves");
        scene.options.terrain = {};
        scene.options.flat_layers = {{"minecraft:stone", 1}, {"minecraft:air", 4}, {"minecraft:glass", 2}};
        const auto start = spawning_pool(scene, "minecraft:lush_caves");
        const auto dry = enable_fish(scene, start);
        require(dry.overworld().random != start.overworld().random && dry.overworld().entities.empty(),
                "dry attempts still advance the level stream");
        const auto changed = scene.step({place({55, -60, 6}, blocks::water_source())});
        const auto live = scene.step();
        scene.open(changed);
        require(scene.step() == live, "private water and pending ticks survive restore");

        // The restored tank has water instead of the template's air and glass.
        const auto school = enable_fish(scene, wet);
        require(!school.overworld().entities.empty(), "the saved section can still produce a school");
    }
}

CIRCUIT_TEST("fish spawning replays a peaceful school and preserves its followers after restart") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        const auto start = spawning_pool(scene, "minecraft:ocean");
        auto legacy = start;
        legacy.spawn_water_ambient = false;
        const auto off = enable_fish(scene, legacy);
        scene.open(start);
        const auto blocked = scene.step();
        require(off.next_entity_id == 1 && blocked.next_entity_id == 1 &&
                off.overworld().random == blocked.overworld().random, "both closed gates skip the draws");

        const auto active = enable_fish(scene, start);
        const auto& group = active.overworld().entities;
        require(group.size() == 8 && active.next_entity_id == 9 &&
                active.overworld().chunks.size() == start.overworld().chunks.size(), "one school on the active ticket");
        const auto born = of_kind(scene.strict->trace(), TraceKind::entity_spawned);
        require(born.size() == group.size(), "one visible birth for each fish");
        const auto first = scene.strict->appearance(level, group.front().id);
        require(first && first->position == Vec3{55.5, -60., 6.5}, "sampled position before movement");
        for (const auto& actor : group) {
            const auto& fish = actor.fish();
            require(actor.kind == EntityKind::cod && actor.uuid != circuit::entity::Uuid{} &&
                    actor.seeded && actor.tick_count == 1 && fish.follow_bonus && fish.speed_attribute &&
                    !fish.zero_chances && !fish.persistent && !fish.from_bucket, "natural birth and first turn");
            require(fish.activity.leader == (actor.id == first->id ? EntityId{} : first->id),
                    "only the oldest is unled");
        }
        const auto saved = scene.step();
        require(enable_fish(scene, start) == active, "the entire draw sequence survives a cold start");
        scene.open(active);
        require(scene.step() == saved, "movement and new groups resume together");
    }
}

CIRCUIT_TEST("fish spawning counts ambient animals across species and exempts buckets and persistence") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        auto seed = spawning_pool(scene, "minecraft:lush_caves");
        for (int i = 0; i < 20; ++i) {
            auto& fish = Pool::add(seed, fish_kinds[i % fish_kinds.size()], 49.5 + i % 5, 10.5 + i / 5);
            fish.fish().no_ai = true;
        }
        const auto full = enable_fish(scene, seed);
        require(full.next_entity_id == 21 && full.overworld().random == seed.overworld().random,
                "twenty unprotected animals fill a single player's allowance");
        for (const bool bucket : {false, true}) {
            auto open = seed;
            auto& last = open.level(level).entities.back().fish();
            last.from_bucket = bucket;
            last.persistent = !bucket;
            const auto school = enable_fish(scene, open);
            require(school.next_entity_id == 29, "the last open slot admits the whole group");
            const auto& all = school.overworld().entities;
            const auto pattern = all.at(20).fish().variant;
            for (std::size_t i = 20; i < all.size(); ++i)
                require(all[i].kind == EntityKind::tropical_fish && all[i].fish().variant == pattern,
                        "a common color pattern within the tropical school");
        }
    }
}

CIRCUIT_TEST("fish spawning rejects unsupported biomes and unavailable players or tickets") {
    Pool scene("java-1.21.8");
    const auto start = spawning_pool(scene, "minecraft:swamp");
    require(enable_fish(scene, start).next_entity_id == 1, "ordinary swamp has no ambient fish");
    scene.options.flat_biome = "minecraft:ocean";
    const auto run = [&](CommandBody change) {
        scene.open(start);
        return scene.step({std::move(change), SetGameRule{"doMobSpawning", 1}});
    };
    require(run(PlayerMode{watcher, 3, false}).next_entity_id == 1, "spectators do not enable spawning");
    require(run(PlayerPresence{watcher, {55.5, -62., 8.5}}).next_entity_id == 1, "inside 24 blocks");
    require(run(PlayerPresence{watcher, {-33.5, -62., 8.5}}).next_entity_id == 1, "beyond 64 blocks");
    const auto unloaded = run(RemoveTicket{11});
    require(unloaded.next_entity_id == 1, "no births in an unloaded column");
    const auto pending = scene.step({ticket(13, {3, 0}, 0)});
    require(pending.next_entity_id == 1, "wait for an active ticket after physical reload");
}


CIRCUIT_TEST("pufferfish poison records a sting even when the visible dose is already stronger or longer") {
    constexpr Vec3 feet{55.5, -62., 8.5};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        scene.open(scene.tank());
        auto seed = scene.step({SetDifficulty{2}, PlayerPresence{watcher, feet}, PlayerMode{watcher, 0}});
        auto& fish = Pool::add(seed, EntityKind::pufferfish, feet.x, feet.z + .6).fish();
        fish.no_ai = true;
        fish.puff = 2;
        for (int amplifier : {0, 1}) {
            seed.players[0].avatar->living.effects = {{18, {{amplifier, 482}}}};
            scene.open(seed);
            const auto next = scene.step({PlayerMove{watcher, feet, 0, 0, true}});
            const auto& life = next.players.at(0).avatar->living;
            const auto events = of_kind(scene.strict->events(), TraceKind::pufferfish_poison);
            require(life.health == 17.f && events.size() == 1 &&
                    (events[0].c & pufferfish_poison::unchanged) && !(events[0].c & pufferfish_poison::silent),
                    "the sting is public even without an effect update");
            const splash_effect::level top{events[0].c};
            require(!top.added() && top.id() == 18 && top.amplifier() == amplifier && top.duration() == 481 &&
                    life.effects == std::vector<effects::Effect>{{18, {{amplifier, 481}}}},
                    "the original level and its normal countdown survive");
        }
    }
}


CIRCUIT_TEST("fish activity cannot enter the livestock feeding or breeding paths") {
    constexpr std::array food{items::cod, items::salmon, items::tropical_fish, items::pufferfish};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        auto seed = scene.tank();
        std::vector<CommandBody> attempts{PlayerPresence{watcher, {55.5, -62., 8.5}}, PlayerMode{watcher, 0},
                                          SetPlayerSlot{watcher, 36, {items::wheat, 4}}};
        for (std::size_t i = 0; i < fish_kinds.size(); ++i) {
            auto& fish = Pool::add(seed, fish_kinds[i], 54.5 + i, 10.5);
            fish.fish().no_ai = true;
            attempts.emplace_back(PlayerFeedAnimal{watcher, fish.id, 0});
            attempts.emplace_back(SetPlayerSlot{watcher, 45, {food[i], 1}});
            attempts.emplace_back(PlayerUseAnimal{watcher, fish.id, 1, true});
        }
        scene.open(seed);
        const auto result = scene.step(std::move(attempts));
        const auto trace = scene.strict->trace();
        const auto rejected = of_kind(trace, TraceKind::command_rejected);
        require(rejected.size() == 8 && std::ranges::all_of(rejected, [](const auto& e) {
            return e.b == static_cast<unsigned>(ErrorCode::not_usable);
        }), "both explicit food and inspected hands refuse all four species");
        const auto& slots = result.players.at(0).slots;
        require(result.next_entity_id == 5 && slots[36] == ItemStack{items::wheat, 4} &&
                slots[45] == ItemStack{items::pufferfish, 1} &&
                of_kind(trace, TraceKind::animal_love_started).empty() && of_kind(trace, TraceKind::animal_bred).empty(),
                "no food, breeding timers or offspring");
    }
}


CIRCUIT_TEST("fish spawning limits salmon from a source and leaves pufferfish solitary") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Pool scene(game);
        const auto river = spawning_pool(scene, "minecraft:frozen_river");
        const auto school = enable_fish(scene, river);
        const auto& salmon = school.overworld().entities;
        require(salmon.size() == 5 && std::ranges::all_of(salmon, [](const auto& body) {
            return body.kind == EntityKind::salmon && body.fish().variant >= 0 && body.fish().variant <= 2;
        }), "a new attempt from the same column cannot exceed the salmon school limit");

        scene.options.flat_biome = "minecraft:warm_ocean";
        auto warm = river;
        warm.level(level).random = LevelRandom(7).state();
        const auto mixed = enable_fish(scene, warm);
        const auto& fish = mixed.overworld().entities;
        require(!fish.empty() && fish.front().kind == EntityKind::pufferfish &&
                std::ranges::all_of(fish, [](const auto& e) {
                    return e.kind == EntityKind::tropical_fish ||
                           (e.kind == EntityKind::pufferfish && !e.fish().activity.leader.value);
                }), "warm water never assigns a pufferfish to a school");

        auto exhausted = river;
        scene.options.flat_biome = "minecraft:frozen_river";
        exhausted.next_entity_id = UINT64_MAX - 2;
        const auto blocked = enable_fish(scene, exhausted);
        require(blocked.next_entity_id == exhausted.next_entity_id && blocked.overworld().entities.empty() &&
                of_kind(scene.strict->trace(), TraceKind::entity_spawned).empty(),
                "reserve a whole accepted group before creating the first identity");
    }
}

} // namespace
