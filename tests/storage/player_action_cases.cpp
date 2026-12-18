// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../rules/rule_stub.hpp"
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/rules.hpp>
#include "memory_fs.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/survival.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>
#include <set>
#include <bit>
#include <cmath>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
namespace storage = circuit::storage;

constexpr circuit::entity::Uuid ns{225, 301};
constexpr auto ow = DimensionId::overworld;
constexpr PlayerKey who{105, 200};

WorldDump start() {
    WorldDump state;
    state.next_entity_id = 1;
    state.entity_namespace = ns;
    return state;
}

// Use each history in a continuous oracle, a production engine and a
// diagnostic strict engine restored at a tick boundary. Replay the
// durable journal independently from its last checkpoint.
struct Actions {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    storage::Checkpoint saved;
    std::unique_ptr<runtime::Engine> oracle, server;
    Admissions admit;
    MemoryFilesystem disk;
    Path root{"/actions"};
    storage::WorldDirectory writer;
    std::vector<TickInput> journal;

    explicit Actions(const char* id, std::shared_ptr<const GameData> data = {}, std::string_view rules = player_rules)
        : bundle(*BundleRegistry::select_for_replay(id, rules).value()),
          saved{id, std::string(rules), 13, start(), {}},
          writer(disk, root, id, saved.rules_id, ns) {
        options.data = std::move(data);
        options.overworld_floor_y = 0;
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 13, options, &saved.state);
        server = runtime::server_engine_factory()(bundle, 13, options, &saved.state);
        writer.checkpoint(saved).value();
        step({ticket(1, {}, 0)});
    }

    void step(std::vector<CommandBody> bodies = {}) {
        const TickInput input{oracle->time() + 1, admit(std::move(bodies))};
        writer.append(input, true).value();
        journal.push_back(input);
        const auto prior = storage::decode_checkpoint(storage::encode_checkpoint(saved), {.expected_entity_namespace = ns}).value();
        auto strict = runtime::strict_engine_factory()(bundle, 13, options, &prior.state);
        strict->advance(input.commands);
        oracle->advance(input.commands);
        server->advance(input.commands);
        saved.state = oracle->dump();
        require(strict->dump() == saved.state && server->dump() == saved.state, "same restored and continuous states");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "ordered evidence and dirty columns");
        require(server->events() == strict->events() && server->trace().empty(), "production events");
    }

    void recover() {
        auto disk_copy = disk.crashed();
        storage::WorldDirectory dir(disk_copy, root, saved.bundle_id, saved.rules_id, ns);
        const auto history = dir.recover().value().value();
        require(history.inputs == journal, "no input changed during journal recovery");
        auto replay = runtime::server_engine_factory()(bundle, 13, options, &history.checkpoint.state);
        for (const auto& input : history.inputs) replay->advance(input.commands);
        require(replay->dump() == saved.state, "journal reproduced all extensions");
        writer.checkpoint(saved).value();
        journal.clear();
    }
};

SetBlock command(BlockPos p, BlockState s) { return {p, s.raw(), std::nullopt, true}; }

CIRCUIT_TEST("adult feeding feedback belongs to one command across a split tick and recovery") {
    constexpr Vec3 feet{8.5, 1, 6.5}, at{8.5, 1, 4.5};
    constexpr PlayerUseAnimal use{who, {1}, 0, true};
    constexpr PlayerFeedAnimal seeds{who, {3}, 1};
    constexpr auto love = TraceKind::animal_love_started;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SpawnAnimal{AnimalSpecies::cow, at},
                SpawnAnimal{AnimalSpecies::sheep, at, 1}, SpawnAnimal{AnimalSpecies::chicken, at, 0, 0, 6800},
                SetPlayerSlot{who, 36, {items::wheat, 2}}, SetPlayerSlot{who, 45, {items::wheat_seeds, 1}}});
        w.recover();
        auto split = runtime::server_engine_factory()(w.bundle, 13, w.options, &w.saved.state);
        w.step({use, use});
        const auto& input = w.journal.back();
        const auto first = split->apply_command_prefix({input.commands.front()});
        const auto retry = split->apply_command_prefix({input.commands.back()});
        require(split->time() + 1 == first.target && first.target == input.tick && first.first_root == 0 &&
                first.events.size() == 3 && first.events[0].kind == TraceKind::command_applied &&
                first.events[1] == TraceRecord{{first.target, Phase::commands, 0, 1}, love, {8, 1, 4}, 1} &&
                first.events[2].kind == TraceKind::player_slot_changed && first.slots.size() == 1,
                "the visible effect precedes the inventory update while time is stopped");
        require(retry.first_root == 1 && retry.events.size() == 1 &&
                retry.events[0].kind == TraceKind::command_rejected && retry.slots.empty(), "already in love");
        split->advance({});
        require(split->dump() == w.saved.state && split->events() == w.server->events() &&
                of_kind(split->events(), love) == std::vector{first.events[1]}, "one command effect in the closed tick");
        w.recover();
        w.step();
        require(of_kind(w.server->events(), love).empty(), "a restored love timer produces no new start");

        w.step({PlayerMode{who, 1}, PlayerFeedAnimal{who, {2}}, seeds, seeds});
        const auto hearts = of_kind(w.server->events(), love);
        require(hearts.size() == 2 && hearts[0].a == 2 && hearts[1].a == 3 &&
                of_kind(w.server->events(), TraceKind::player_slot_changed).empty(),
                "creative feeding with both hands keeps distinct effects without consumption");
        w.recover();
        w.step({PlayerMode{who, 0}, SetPlayerSlot{who, 36, {items::bucket, 1}}, use, seeds});
        require(w.server->player(who)->slots[36].item == items::milk_bucket &&
                of_kind(w.server->events(), love).empty(), "neither milking nor repeated feeding starts love");
        w.recover();
    }
}

CIRCUIT_TEST("feeding charges the selected hand and preserves distinct age, growth and love fields") {
    constexpr Vec3 feet{8.5, 1, 6.5}, at{8.5, 1, 4.5};
    constexpr PlayerFeedAnimal adult{who, {1}}, calf{who, {2}}, sheep{who, {3}}, chick{who, {4}, 1};
    const ItemStack wheat{items::wheat, 1}, seeds{items::wheat_seeds, 1};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        const auto slot = [&](int index) { return w.server->player(who)->slots[index]; };
        const auto animal = [&](std::size_t i) { return w.saved.state.overworld().entities.at(i - 1).animal(); };
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SpawnAnimal{AnimalSpecies::cow, at, 0, -8},
                SpawnAnimal{AnimalSpecies::cow, at, -219, 100}, SpawnAnimal{AnimalSpecies::sheep, at, 2},
                SpawnAnimal{AnimalSpecies::chicken, at, -1, 0, 6800}, SetPlayerSlot{who, 36, {items::wheat, 3}},
                SetPlayerSlot{who, 45, seeds}, PlayerUseAnimal{who, {1}}, calf, calf, sheep, PlayerFeedAnimal{who, {4}},
                chick, chick, adult, adult});
        require(slot(36).empty() && slot(45).empty() &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 5,
                "bucket action, cooldown, wrong food and two empty hands refused");
        require(animal(1).timers.in_love == 599 && animal(1).love_cause == who && animal(1).forced_age == 0,
                "negative prior love replaced by the current player");
        require(animal(2).timers.age == -198 && animal(2).forced_age == 20 && !animal(2).timers.in_love &&
                !animal(2).love_cause, "two uses at -219 and -199 before one active tick");
        require(animal(3).timers.age == 1 && !animal(3).love_cause, "positive cooldown blocks feeding");
        require(animal(4).timers.age == 0 && !animal(4).forced_age && !animal(4).love_cause &&
                animal(4).timers.egg_lay_time == 6799, "last seed spent a tick before maturity");
        w.recover();
        w.step({SetPlayerSlot{who, 36, wheat}, adult, sheep, SetPlayerSlot{who, 45, seeds}});
        require(slot(36) == wheat && animal(3).timers.age == 0 &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 2, "positive love or age refuses");
        w.step({sheep, PlayerMode{who, 1}, chick, chick});
        require(slot(36).empty() && slot(45) == seeds && animal(3).love_cause == who && animal(4).love_cause == who &&
                animal(3).timers.in_love == 599 && animal(4).timers.in_love == 599,
                "newly eligible sheep, creative offhand and repeated request");
        w.recover();
        w.step({SetPlayerSlot{who, 36, {items::bucket, 1}}, calf, PlayerMode{who, 3}, chick,
                PlayerMode{who, 0}, RemoveEntity{{2}}, SetPlayerSlot{who, 36, wheat}, calf});
        require(slot(36) == wheat && of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 3,
                "feeding never milks, stale target and spectator are refused");
        w.recover();
    }
}

CIRCUIT_TEST("animal feeding uses the effective pose and the current juvenile box") {
    constexpr Vec3 at{8.5, 1, 4.5};
    constexpr PlayerFeedAnimal use{who, {1}};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        const double dy = static_cast<double>(1.27f) - static_cast<double>(.7f) / 2;
        const double reach = at.z + .4f / 4 + std::sqrt(36 - dy * dy);
        const Vec3 inside{at.x, 1, reach - .00001}, outside{at.x, 1, reach + .00001};
        const ItemStack seeds{items::wheat_seeds, 2};
        w.step({PlayerPresence{who, inside}, PlayerMode{who, 0}, SpawnAnimal{AnimalSpecies::chicken, at, -400, 0, 6800},
                SetPlayerSlot{who, 36, seeds}, use, PlayerSneak{who}, use});
        require(w.server->player(who)->slots[36] == ItemStack{items::wheat_seeds, 1} &&
                w.saved.state.overworld().entities.front().animal().forced_age == 40 &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 1, "inside only after crouching");
        w.step({PlayerPresence{who, outside}, PlayerSneak{who}, use});
        require(w.server->player(who)->slots[36].count == 1 && of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 1,
                "outside even after crouching");
        w.recover();
    }
}

CIRCUIT_TEST("feeding rounds whole seconds in single precision and updates signed counters without undefined overflow") {
    constexpr Vec3 at{8.5, 4, 4.5};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        w.step({PlayerPresence{who, {8.5, 1, 6.5}}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, {items::wheat, 8}},
                SpawnAnimal{AnimalSpecies::cow, at, INT32_MIN}, PlayerFeedAnimal{who, {1}},
                SpawnAnimal{AnimalSpecies::cow, at, -2147483647}, PlayerFeedAnimal{who, {2}},
                SpawnAnimal{AnimalSpecies::cow, at, -2147483601}, PlayerFeedAnimal{who, {3}}});
        const auto& first = w.saved.state.overworld().entities;
        require(first.at(0).position == at && first[0].animal().forced_age == INT32_MIN &&
                first[0].animal().timers.age == INT32_MIN + 1, "minimum age before the first tick");
        require(first.at(1).animal().forced_age == 214748380 && first.at(2).animal().forced_age == 214748360,
                "integer division alone and scaling the original tick count both disagree");
        w.recover();
        auto checkpoint = w.saved;
        auto& animals = checkpoint.state.level(ow).entities;
        animals[0].animal().timers.age = INT32_MIN;
        animals[0].animal().forced_age = INT32_MAX;
        animals[1].animal().timers.age = -24000;
        animals[1].animal().forced_age = INT32_MAX;
        animals[2].animal().timers.age = -200;
        animals[2].animal().forced_age = -35;
        animals[2].animal().love_cause = PlayerKey{};
        const auto snapshot = storage::decode_checkpoint(storage::encode_checkpoint(checkpoint)).value();
        const auto commands = w.admit({PlayerFeedAnimal{who, {1}}, PlayerFeedAnimal{who, {2}}, PlayerFeedAnimal{who, {3}}});
        for (const auto& factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory(),
                                    runtime::server_engine_factory()}) {
            auto engine = factory(w.bundle, 13, w.options, &snapshot.state);
            engine->advance(commands);
            const auto state = engine->dump();
            const auto& after = state.overworld().entities;
            require(after.at(0).animal().timers.age == 0 && after[0].animal().forced_age == -1 &&
                    after[0].position.y == at.y - static_cast<double>(1.4f) / 2,
                    "growth crosses zero, returns to -1 and matures again on the active tick");
            require(after.at(1).animal().timers.age == -21599 && after[1].animal().forced_age == -2147481249,
                    "forced growth wraps independently");
            require(after.at(2).animal().timers.age == -179 && after[2].animal().forced_age == -15 &&
                    after[2].animal().love_cause == PlayerKey{}, "a juvenile retains the explicit previous cause");
        }
    }
}

CIRCUIT_TEST("item histories use the live hand, player position and collision shape at admission") {
    constexpr PlayerUseItem ray{who, 36, {8.5, 2.62, 6.5}, 0, 0, 4.5, true, {}, true};
    constexpr Vec3 feet{8.5, 1, 3.5};
    constexpr BlockPos wall{8, 2, 5}, source{8, 2, 7};
    const ItemStack bucket{items::bucket, 1}, water{items::water_bucket, 1};
    const auto low = registry_block("oak_slab", {{"type", "bottom"}, {"waterlogged", "false"}});
    const auto wet = registry_block("oak_slab", {{"type", "bottom"}, {"waterlogged", "true"}});
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        const auto hand = [&] { return w.server->player(who)->slots[36]; };
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, bucket},
                command(wall, blocks::stone()), command(source, blocks::water_source()), ray});
        require(hand() == bucket && w.server->block(ow, source) == blocks::water_source(),
                "the supplied eye beyond a wall cannot reach through it");
        w.step({command(wall, low), PlayerSneak{who}, ray});
        require(hand() == bucket && w.server->block(ow, source) == blocks::water_source(),
                "lowering the eyes brings the bottom slab into view");
        w.step({PlayerSneak{who}, PlayerSneak{who, false}, PlayerResume{who, 1}, ray});
        require(hand() == bucket, "the original slot is no longer the selected hand");
        w.step({PlayerResume{who, 0}, ray});
        require(hand() == water && w.server->block(ow, source) == blocks::air(),
                "the standing player can see the source over the slab");
        w.recover();
        w.step({PlayerSneak{who}, ray});
        require(hand() == bucket && w.server->block(ow, wall) == wet, "fill the slab hit by the crouching player");
        w.step({ray});
        require(hand() == water && w.server->block(ow, wall) == low, "drain the water above the solid portion");
        w.recover();
    }
}

CIRCUIT_TEST("a face at exactly the interaction distance is excluded for both player modes") {
    constexpr BlockPos target{8, 2, 8}, poured{8, 2, 7};
    const ItemStack water{items::water_bucket, 1}, bucket{items::bucket, 1};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool survival : {true, false}) {
        Actions w(id);
        const double range = survival ? 4.5 : 5;
        const Vec3 feet{8.5, 1, 8 - range};
        const PlayerUseItem ray{who, 45, {8.5, 2.62, feet.z}, 0, 0, range, survival, {}, true};
        w.step({PlayerPresence{who, feet}, PlayerMode{who, std::uint8_t(!survival)}, SetPlayerSlot{who, 45, water},
                command(target, blocks::stone()), ray});
        require(w.server->block(ow, poured) == blocks::air() && w.server->player(who)->slots[45] == water,
                "the exact endpoint is a miss");
        w.step({PlayerPresence{who, {feet.x, feet.y, feet.z + 0.01}}, ray});
        require(w.server->block(ow, poured) == blocks::water_source() &&
                w.server->player(who)->slots[45] == (survival ? bucket : water),
                "a relocation before use changes the accepted origin");
        w.recover();
    }
}

CIRCUIT_TEST("a recorded click still controls old bucket inputs after checkpoint recovery") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    constexpr BlockPos floor{8, 0, 5}, poured{8, 1, 5};
    constexpr PlayerUseItem click{who, 36, {8.5, 2.62, 3.5}, 0, 0, 5.5, true,
                                  BlockHit{floor, Direction::up, 0.5f, 1, 0.5f}};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        auto miss = click;
        miss.hit.reset();
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, {items::water_bucket, 1}},
                command({8, 2, 6}, blocks::stone()), miss});
        require(w.server->block(ow, {8, 2, 5}) == blocks::air() &&
                w.server->player(who)->slots[36].item == items::water_bucket, "no inferred hit for tag 26");
        w.step({click});
        require(w.server->block(ow, poured) == blocks::water_source() &&
                w.server->player(who)->slots[36].item == items::bucket, "explicit click retained even at pitch zero");
        w.recover();
    }
}

CIRCUIT_TEST("milk uses the current player, current hand and adult cow at command time") {
    constexpr Vec3 feet{8.5, 1, 6.5}, at{8.5, 1, 4.5};
    constexpr PlayerUseAnimal main{who, {1}}, other{who, {1}, 1};
    const ItemStack milk{items::milk_bucket, 1}, bucket{items::bucket, 1}, pair{items::bucket, 2};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        const auto slot = [&](int index) { return w.server->player(who)->slots[index]; };
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SpawnAnimal{AnimalSpecies::cow, at},
                SpawnAnimal{AnimalSpecies::cow, at, -1}, SpawnAnimal{AnimalSpecies::sheep, at},
                SpawnAnimal{AnimalSpecies::chicken, at, 0, 0, 6000}, SpawnAnimal{AnimalSpecies::cow, at, 1200},
                SetPlayerSlot{who, 36, bucket}, other, PlayerUseAnimal{who, {2}}, PlayerUseAnimal{who, {3}},
                PlayerUseAnimal{who, {4}}, PlayerUseAnimal{who, {6}}, PlayerUseAnimal{{77, 88}, {1}}});
        require(slot(36) == bucket && of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 6,
                "empty offhand, juvenile, other species, missing target and absent player");
        w.step({PlayerUseAnimal{who, {2}}, main, SetPlayerSlot{who, 45, pair}, other});
        require(slot(36) == milk && slot(37) == milk && slot(45) == bucket, "new adult, used hand and offhand stack");
        w.step({SetPlayerSlot{who, 37, pair}, PlayerResume{who, 1}, PlayerUseAnimal{who, {5}}, main, other});
        require(slot(36) == milk && slot(37) == milk && slot(38) == milk && slot(45) == milk,
                "repeated use, selection, positive cow age and offhand in one tick");
        w.recover();
        w.step({SetPlayerSlot{who, 37, pair}, PlayerMode{who, 1}, main, main});
        require(slot(37) == pair && slot(39).empty(), "creative already has milk");
        w.step({SetPlayerSlot{who, 36, {}}, SetPlayerSlot{who, 38, {}}, main});
        require(slot(36).empty(), "an existing offhand milk bucket suppresses a creative duplicate");
        w.step({SetPlayerSlot{who, 45, {}}, main, main});
        require(slot(36) == milk && slot(37) == pair && slot(38).empty(), "one milk, no cost in creative");
        w.step({PlayerMode{who, 3}, main, PlayerMode{who, 0}, SetPlayerSlot{who, 37, {items::wheat, 1}},
                main, SetPlayerSlot{who, 37, bucket}, PlayerPresence{who, {}, false, false}, main});
        require(slot(37) == bucket && of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 3,
                "spectator, unsupported food and disconnected player cannot act");
        w.step({PlayerResume{who, 1}, RemoveEntity{{1}}, main});
        require(slot(37) == bucket && !w.server->entity(ow, {1}), "retired simulation ID");
        w.recover();
    }
}

CIRCUIT_TEST("animal use resolves eye distance with the effective pose in admission order") {
    const ItemStack bucket{items::bucket, 1};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        w.step({SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 4.5}},
                SpawnAnimal{AnimalSpecies::cow, {1.5, 1.0 + 1.62f + 6.0, 4.5}}});
        const auto probe = [&](Vec3 camera, std::uint8_t mode, bool expected, std::uint64_t target = 1) {
            w.step({PlayerPresence{who, camera}, PlayerMode{who, mode}, SetPlayerSlot{who, 36, bucket},
                    PlayerUseAnimal{who, {target}}});
            require(w.server->player(who)->slots[36].item == (expected && mode == 0 ? items::milk_bucket : items::bucket),
                    "survival reach or creative preservation");
            require(of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == (expected ? 0u : 1u),
                    "strict nearest-point distance");
        };
        probe({8.5, 1, 10.945965297135777}, 0, true);
        probe({8.5, 1, 10.945965297135778}, 0, false);
        probe({8.5, 1, 12.946974415161572}, 1, true);
        probe({8.5, 1, 12.946974415161574}, 1, false);
        probe({13.15, 1, 9.15}, 0, true);
        probe({13.25, 1, 9.25}, 0, false);
        probe({1.5, 1, 4.5}, 0, false, 2);
        probe({8.5, 1, 10.948}, 0, false);
        w.step({PlayerUseAnimal{who, {1}}, PlayerSneak{who}, PlayerUseAnimal{who, {1}}});
        require(w.server->player(who)->slots[36].item == items::milk_bucket &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 1,
                "only the second use benefits from crouching");
        w.step({SetPlayerSlot{who, 36, bucket}, PlayerUseAnimal{who, {1}}});
        require(w.server->player(who)->slots[36] == bucket, "sneak does not persist into the next batch");
        w.step({place({8, 2, 10}, blocks::stone())});
        w.step({PlayerSneak{who}, PlayerUseAnimal{who, {1}}});
        require(w.server->player(who)->slots[36] == bucket &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 1,
                "a crawl space cannot be treated as ordinary crouching");
        w.step({place({8, 2, 10}, blocks::air()), place({8, 3, 10}, blocks::stone()),
                PlayerPresence{who, {8.5, 1.5, 10.948}}, SpawnAnimal{AnimalSpecies::cow, {8.5, 1.5, 4.5}}});
        w.step({PlayerUseAnimal{who, {3}}});
        require(w.server->player(who)->slots[36].item == items::milk_bucket,
                "a forced crouch benefits from the lower eye even without a key press");
        w.recover();
    }
}

CIRCUIT_TEST("sneak release restores standing reach without clearing a forced posture") {
    constexpr PlayerSneak press{who}, release{who, false};
    constexpr PlayerUseAnimal use{who, {1}};
    const ItemStack milk{items::milk_bucket, 1};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        w.step({PlayerPresence{who, {8.5, 1, 10.948}}, PlayerMode{who, 0},
                SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 4.5}}, SetPlayerSlot{who, 36, {items::bucket, 4}}});
        w.step({release, use, press, use, release, release, use, press, use});
        const auto slot = [&](int index) { return w.server->player(who)->slots[index]; };
        require(slot(36) == ItemStack{items::bucket, 2} && slot(37) == milk && slot(38) == milk && slot(39).empty() &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 2, "only the two held uses are in reach");
        w.step({use});
        require(slot(36) == ItemStack{items::bucket, 2}, "a final press does not outlive its tick");
        w.step({place({8, 3, 10}, blocks::stone()), PlayerPresence{who, {8.5, 1.5, 10.948}},
                SpawnAnimal{AnimalSpecies::cow, {8.5, 1.5, 4.5}}});
        w.step({press, release, PlayerUseAnimal{who, {2}}});
        require(slot(36) == ItemStack{items::bucket, 1} && slot(39) == milk, "forced crouch remains after release");
        w.recover();
    }
}

CIRCUIT_TEST("a full survival inventory drops one milk with a replayable pose-dependent launch") {
    constexpr Vec3 feet{8.5, 1, 6.5};
    constexpr PlayerUseAnimal use{who, {1}};
    const ItemStack bucket{items::bucket, 1}, full{items::bucket, 16};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        std::vector<CommandBody> setup{PlayerPresence{who, feet}, PlayerMove{who, feet, 180, 0, true},
                                       SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 4.5}}};
        for (std::uint8_t i = 9; i < 45; ++i) setup.emplace_back(SetPlayerSlot{who, i, {items::stone, 64}});
        setup.emplace_back(SetPlayerSlot{who, 36, full});
        setup.emplace_back(use);
        w.step(std::move(setup));
        const auto held = [&] { return w.server->player(who)->slots[36]; };
        require(held() == full && w.saved.state.next_entity_id == 2, "full creative inventory makes no drop");
        w.step({PlayerMode{who, 0}, SetPlayerSlot{who, 36, bucket}, use});
        require(held() == ItemStack{items::milk_bucket, 1} && w.saved.state.next_entity_id == 2,
                "a full bag does not prevent a single bucket being filled in place");
        w.recover();
        for (const bool crouch : {false, true}) {
            std::vector<CommandBody> actions{SetPlayerSlot{who, 36, full}};
            if (crouch) actions.emplace_back(PlayerSneak{who});
            actions.emplace_back(use);
            w.step(std::move(actions));
            const auto pos = of_kind(w.oracle->trace(), TraceKind::entity_spawn_position);
            const auto motion = of_kind(w.oracle->trace(), TraceKind::entity_spawn_velocity);
            const auto launched = [&](std::uint64_t bits) { return std::bit_cast<double>(bits); };
            require(held() == ItemStack{items::bucket, 15} && pos.size() == 1 && motion.size() == 1,
                    "exchange one bucket for one drop");
            require(launched(pos[0].a) == feet.x && launched(pos[0].c) == feet.z &&
                    launched(pos[0].b) == feet.y + (crouch ? 1.27f : 1.62f) - 0.3f,
                    "drop at the current eye position less the float offset");
            require(std::abs(launched(motion[0].a)) < .04 && std::abs(launched(motion[0].c) + .3) < .04 &&
                    launched(motion[0].b) > 0 && launched(motion[0].b) < .2, "facing negative Z with upward spread");
            const auto& e = w.saved.state.overworld().entities.back();
            const auto& item = e.item();
            require(e.id.value == (crouch ? 3u : 2u) && e.uuid != circuit::entity::Uuid{} &&
                    item.stack == ItemStack{items::milk_bucket, 1} && item.pickup_delay == 39 && item.age == 1 &&
                    item.health == 5 && item.fire == (w.bundle.protocol == 769 ? -1 : 0) && !item.command_summon &&
                    item.rotation.yaw >= 0 && item.rotation.yaw < 360 && item.rotation.pitch == 0, "first drop step");
            w.recover();
        }
        w.step();
        require(w.saved.state.overworld().entities.size() == 3, "independent nonstackable drops survive restoration");
    }
}

CIRCUIT_TEST("animal use refuses unavailable state before applying any effect") {
    struct Context final : rules::RuleStub {
        using RuleStub::RuleStub;
        PlayerInventory inv;
        Entity cow{EntityKind::cow};
        std::optional<Generation> column{Generation{1}};
        bool rejected{};
        std::optional<Generation> chunk_generation(ChunkPos) override { return column; }
        const Entity* peek_entity(EntityId id) override { return id == cow.id ? &cow : nullptr; }
        std::optional<Presence> presence_of(PlayerKey) override { return Presence{who, {8.5, 1, 6.5}}; }
        const PlayerInventory* peek_player(PlayerKey) override { return &inv; }
        std::uint32_t record(TraceKind kind, BlockPos, std::uint64_t, std::uint64_t, std::uint64_t) override {
            require(!rejected && kind == TraceKind::command_rejected, "one rejection, no side effects");
            rejected = true;
            return 0;
        }
    };
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(id, player_rules);
        Context ctx(b);
        ctx.inv.player = who;
        auto& actor = ctx.inv.avatar.emplace();
        actor.position = {8.5, 1, 6.5};
        actor.game_mode = 0;
        ctx.inv.slots[36] = {items::bucket, 1};
        ctx.cow.id = {1};
        ctx.cow.position = {8.5, 1, 4.5};
        ctx.cow.animal() = {{0, 0, {}, true}, true};
        AvatarPoses poses;
        const auto attempt = [&](const AvatarPoses* sample) {
            const auto before = ctx.inv;
            ctx.rejected = false;
            apply_command(ctx, {1, PlayerUseAnimal{who, {1}}}, sample);
            require(ctx.rejected && ctx.inv == before, "refusal precedes mutable access or random draws");
        };
        attempt(nullptr);
        actor.living.dead = true;
        attempt(&poses);
        actor.living.dead = false;
        actor.dimension = DimensionId::the_nether;
        attempt(&poses);
        actor.dimension = ow;
        ctx.cow.returns = 9;
        attempt(&poses);
        ctx.cow.returns = 0;
        ctx.column.reset();
        attempt(&poses);
        ctx.column = Generation{1};
        ctx.inv.slots[36] = named(items::bucket, 1, "named", 0, b.protocol);
        attempt(&poses);
    }
}

CIRCUIT_TEST("operator observer pulses reproduce the six directions without changing direct sets") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions world(id);
        std::vector<BlockPos> cells;
        std::vector<CommandBody> lamps, set, same, powered, lower;
        int n = 0;
        for (auto d : all_directions) {
            const BlockPos p{3 + (n % 3) * 5, 5, 3 + (n / 3) * 5};
            ++n;
            cells.push_back(p);
            lamps.push_back(place(p.relative(opposite(d)), blocks::lamp()));
            set.emplace_back(command(p, blocks::observer(d)));
            same.emplace_back(command(p, blocks::observer(d)));
            powered.emplace_back(command(p, blocks::observer(d, true)));
            lower.emplace_back(command(p, blocks::observer(d)));
        }
        constexpr BlockPos direct{10, 4, 13}, fresh{3, 4, 13};
        set.push_back(place(direct, blocks::observer(Direction::east)));
        set.emplace_back(command(fresh, blocks::observer(Direction::south, true)));
        world.step(lamps);
        const auto verify = [&](int step, bool lowering = false) {
            const auto& state = world.saved.state;
            const auto& pending = state.overworld().ticks;
            for (std::size_t i = 0; i < cells.size(); ++i) {
                const auto p = cells[i];
                const auto lamp = p.relative(opposite(all_directions[i]));
                const bool pulse = step == 2 || step == 3;
                require(state_at(state, p) == blocks::observer(all_directions[i], pulse) &&
                        state_at(state, lamp) == blocks::lamp((lowering || step >= 2) && step < 8), "pulse and delayed lamp");
                const auto due = [&](BlockPos at, BlockType block, int wait) {
                    return std::ranges::count_if(pending, [&](const auto& entry) {
                        const auto& t = entry.tick;
                        return t.pos == at && t.block == block && t.priority == 0 && t.due == state.time + wait;
                    });
                };
                if (step < 4) require(due(p, BlockType::observer, step % 2 ? 1 : 2) == 1, "pending observer delay");
                if (step >= 4 && step < 8) require(due(lamp, BlockType::redstone_lamp, 8 - step) == 1, "lamp delay");
                if (lowering && step < 4) require(due(lamp, BlockType::redstone_lamp, 4 - step) == 1, "earlier lamp delay");
            }
            const auto queued = (step < 4 ? 1u : 0u) + ((lowering || step >= 4) && step < 8 ? 1u : 0u);
            require(pending.size() == cells.size() * queued, "no stray pulse or duplicate");
            require(state_at(state, direct) == blocks::observer(Direction::east) &&
                    state_at(state, fresh) == blocks::observer(Direction::south), "direct set and fresh powered control");
        };
        const auto pulse = [&](const std::vector<CommandBody>& inputs, bool lowering = false) {
            world.step(inputs);
            verify(1, lowering);
            world.recover();
            for (int tick = 2; tick <= 8; ++tick) {
                world.step();
                verify(tick, lowering);
            }
        };
        pulse(set);
        pulse(same);
        for (int i = 0; i < 2; ++i) {
            world.step(powered);
            require(world.saved.state.overworld().ticks.empty(), "no pulse when forcing existing observers on");
            for (const auto p : cells) require(state_at(world.saved.state, p).flag(), "held powered");
        }
        pulse(lower, true);
        world.recover();
    }
}

CIRCUIT_TEST("v14 animal inputs bind identity and seed at birth before timer or output changes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions world(id);
        const auto& b = world.bundle;
        // No bad position may consume an id or generate a remote column.
        world.step({SpawnAnimal{AnimalSpecies::cow, {1, 1e12, 0}},
                    SpawnAnimal{AnimalSpecies::sheep, {2048, 1, 0}}});
        const auto refused = of_kind(world.oracle->trace(), TraceKind::command_rejected);
        require(refused.size() == 2 && refused[0].b == static_cast<unsigned>(ErrorCode::out_of_bounds) &&
                refused[1].b == static_cast<unsigned>(ErrorCode::unloaded_chunk) && world.saved.state.next_entity_id == 1,
                "bounds and loaded column precede allocation");
        const std::array births{
            SpawnAnimal{AnimalSpecies::chicken, {1.5, 1, 1.5}, 0, 2, 3},
            SpawnAnimal{AnimalSpecies::cow, {6.5, 1, 3.5}, -3, 5},
            SpawnAnimal{AnimalSpecies::sheep, {8.5, 1, 9.5}, 1, 2}};
        world.step({births[0], births[1], births[2]});
        require(world.saved.state.next_entity_id == 4 && world.saved.state.overworld().entities.size() == 3, "three births");
        std::set<circuit::entity::Uuid> uuids;
        for (std::size_t i = 0; i < births.size(); ++i) {
            const auto& e = world.saved.state.overworld().entities.at(i);
            const auto start_state = animal::initialize(births[i], EntityId{i + 1}, b.world).value();
            const auto first = animal::advance(start_state).value().after;
            require(e.id.value == i + 1 && e.uuid != circuit::entity::Uuid{} && uuids.insert(e.uuid).second &&
                    e.position == births[i].position && e.seeded && e.own_random == first.random_state &&
                    animal_species(e.kind) == first.species && e.animal().no_gravity && e.animal().timers == first.timers &&
                    e.tick_count == 1 && !entity_payload_fault(e), "first tick sees the exact birth stream and timer");
        }
        world.recover();
        world.step();
        world.step();
        const auto& animals = world.saved.state.overworld().entities;
        require(animals.size() == 4 && animals[3].kind == EntityKind::item && animals[3].item().stack.count == 1 &&
                animals[3].item().stack.item == items::by_name("minecraft:egg").value() &&
                animals[3].uuid != circuit::entity::Uuid{} && !uuids.contains(animals[3].uuid), "one independent egg");
        require(animals[1].animal().timers.age == 0 && animals[0].animal().timers.egg_lay_time.value() >= 6000,
                "maturity and renewal survive a checkpoint");
        world.recover();
    }
}

CIRCUIT_TEST("recorded wear resolves on the actual submitted stack for breaks and uses") {
    auto data = std::make_shared<GameData>();
    data->enchantments_of = [](const auto&, bool) {
        return std::vector<std::pair<std::uint32_t, int>>{{7, 0}, {8, 1}, {9, 1}};
    };
    data->enchantment_effects[7].item_damage.emplace_back().chance.a = 1;
    auto& mismatch = data->enchantment_effects[8].item_damage.emplace_back();
    mismatch.requirement.emplace().items = {"minecraft:iron_sword"};
    mismatch.chance.a = 1;
    data->enchantment_effects[9].item_damage.emplace_back().chance.a = 0.5f;
    auto derived = Rng::derive({7, who.hi, who.lo, 5});
    Rng restored(Rng::derive_seed({7, who.hi, who.lo, 5}));
    for (int n = 0; n < 16; ++n) require(derived.next() == restored.next(), "record the state before the first draw");

    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, data);
        const auto& b = w.bundle;
        w.step({PlayerPresence{who, {1.5, 1, 1.5}}, PlayerMode{who, 0}});
        const auto slot = [&] { return w.server->player(who)->slots[36]; };
        constexpr BlockPos at{3, 1, 1};
        const auto pick = items::by_name("minecraft:iron_pickaxe").value();
        const auto protected_pick = named(pick, 1, "protected", 0, b.protocol);
        const ItemStack plain{pick, 1};
        // Independent SplitMix64 vectors have first floats about 0.883
        // and 0.113 respectively, before the 0.5 chance comparison.
        require(!spares_durability(protected_pick, data.get(), 0) && spares_durability(protected_pick, data.get(), 3) &&
                !spares_durability(plain, data.get(), 3) && !spares_durability(protected_pick, nullptr, 3),
                "a matching effect uses the first draw, including stream zero");
        PlayerBreak mine{who, at, true, 36, false, 3};
        w.step({SetPlayerSlot{who, 36, plain}, place(at, blocks::stone()), SetPlayerSlot{who, 36, protected_pick}, mine});
        require(slot() == protected_pick && state_at(w.saved.state, at).is_air(), "newly equipped tool is protected");
        mine.wear_stream = 0;
        w.step({place(at, blocks::stone()), mine, mine});
        require(slot().damage == 1, "pay once even with a second rejected attempt");
        mine.wear_stream = 3;
        w.step({SetPlayerSlot{who, 36, plain}, place(at, blocks::stone()), mine});
        require(slot() == ItemStack{pick, 1, 1}, "a plain replacement never inherits the exemption");
        w.step({place(at, blocks::stone()), PlayerBreak{who, at, true, 36, true}});
        require(slot().damage == 1, "legacy decision remains authoritative");
        w.recover();

        const auto type = registry::find_block(b.schema.content_release, "pumpkin");
        const auto pumpkin = BlockState::registered(registry::state_of(*type, {}).value());
        const auto shears = items::by_name("minecraft:shears").value();
        const auto last = static_cast<std::uint16_t>(items::info(shears)->max_damage - 1);
        const auto protected_shears = named(shears, 1, "protected", last, b.protocol);
        PlayerUse use{who, 36, at, Direction::north};
        use.survival = true;
        use.wear_stream = 3;
        w.step({SetPlayerSlot{who, 36, protected_shears}, place(at, pumpkin), use});
        require(slot() == protected_shears && state_at(w.saved.state, at) != pumpkin, "carve with exemption");
        use.wear_stream = 0;
        w.step({place(at, blocks::stone()), use});
        require(slot() == protected_shears, "no wear for an inert action");
        w.step({place(at, pumpkin), use});
        require(slot().empty() && state_at(w.saved.state, at) != pumpkin, "consume the last point after success");
        w.recover();
    }
}

CIRCUIT_TEST("player shears carve and harvest in either hand across checkpoints and replay") {
    constexpr BlockPos target{7, 1, 6};
    constexpr Vec3 home{7.5, 1, 10.5};
    const auto seeds = items::by_name("minecraft:pumpkin_seeds").value();
    const auto comb = items::by_name("minecraft:honeycomb").value();
    const auto shears = items::by_name("minecraft:shears").value();
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (auto hand : {hotbar_first, offhand_slot}) for (bool sneak : {false, true}) for (bool survival : {true, false}) {
            Actions w(id);
            const auto state = [&](std::string_view name, std::vector<registry::Property> props) {
                const auto type = registry::find_block(w.bundle.schema.content_release, name).value();
                return BlockState::registered(registry::state_of(type, props).value());
            };
            const auto hive = [&](std::string_view name, std::string value) {
                return state(name, {{"facing", "south"}, {"honey_level", std::move(value)}});
            };
            w.step({PlayerPresence{who, home}, PlayerMode{who, static_cast<std::uint8_t>(!survival)},
                    SetPlayerSlot{who, hotbar_first, {shears, 1}}});
            if (hand == offhand_slot) w.step({SwapHands{who, hotbar_first}});
            const auto other = hand == offhand_slot ? hotbar_first : offhand_slot;
            unsigned damage = 0, seed_count = 0, comb_count = 0;
            const auto check_use = [&](BlockState before, Direction face, BlockState after, unsigned drops) {
                PlayerUse use{who, hand, target, face, Direction::south, Direction::south, sneak, survival, 3, 3};
                if (survival) use.wear_stream = 0;
                w.step({command(target, before), use});
                const bool success = !sneak && drops != 0;
                if (success && survival) ++damage;
                if (success && drops == 4) seed_count += 4;
                if (success && drops == 3) comb_count += 3;
                const auto p = w.server->player(who).value();
                require(p.slots[other].empty() && p.slots[hand].item == shears && p.slots[hand].count == 1 &&
                        p.slots[hand].damage == damage, "charge only the hand that used the tool");
                require(state_at(w.saved.state, target) == (success ? after : before), "face, shift and honey level");
                require(count_items(w.saved.state, seeds) == seed_count && count_items(w.saved.state, comb) == comb_count,
                        "four seeds or three pieces of honeycomb per use");
            };
            check_use(state("pumpkin", {}), Direction::south, state("carved_pumpkin", {{"facing", "south"}}), 4);
            check_use(state("pumpkin", {}), Direction::up, state("carved_pumpkin", {{"facing", "north"}}), 4);
            w.recover();
            for (const auto name : {"beehive", "bee_nest"})
                check_use(hive(name, "5"), Direction::south, hive(name, "0"), 3);
            check_use(hive("beehive", "3"), Direction::south, hive("beehive", "3"), 0);
            w.recover();
        }
    }
}

CIRCUIT_TEST("an offhand use at the last durability point follows the stack at execution") {
    auto data = std::make_shared<GameData>();
    data->enchantments_of = [](const auto&, bool) {
        return std::vector<std::pair<std::uint32_t, int>>{{3, 1}};
    };
    data->enchantment_effects[3].item_damage.emplace_back().chance.a = 1;
    const auto shears = items::by_name("minecraft:shears").value();
    const auto last = static_cast<std::uint16_t>(items::info(shears)->max_damage - 1);
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, data);
        constexpr BlockPos at{4, 1, 2};
        const auto protected_tool = named(shears, 1, "protected", last, w.bundle.protocol);
        const ItemStack plain{shears, 1, last};
        const auto pumpkin = registry_block("pumpkin");
        PlayerUse use{who, offhand_slot, at, Direction::east, Direction::north, Direction::north, false, true, 3, 3};
        use.wear_stream = 1;
        w.step({PlayerPresence{who, {4.5, 1, 6.5}}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, protected_tool},
                SetPlayerSlot{who, offhand_slot, plain}});
        w.step({command(at, pumpkin), SwapHands{who}, use});
        const auto first = w.server->player(who).value();
        require(first.slots[offhand_slot] == protected_tool && first.slots[36] == plain &&
                state_at(w.saved.state, at) != pumpkin, "newly equipped tool is spared");
        w.step({command(at, pumpkin), SwapHands{who}, use});
        const auto last_use = w.server->player(who).value();
        require(last_use.slots[offhand_slot].empty() && last_use.slots[36] == protected_tool &&
                state_at(w.saved.state, at) != pumpkin, "break only the plain tool");
        w.recover();
    }
}
CIRCUIT_TEST("automatic animal use reads the live hand and keeps bucket and food histories distinct") {
    constexpr Vec3 feet{8.5, 1, 6.5}, at{8.5, 1, 4.5};
    constexpr PlayerUseAnimal use{who, {1}, 0, true}, bucket_only{who, {1}};
    constexpr PlayerFeedAnimal feed_only{who, {1}};
    const ItemStack bucket{items::bucket, 1}, milk{items::milk_bucket, 1}, wheat{items::wheat, 1};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SpawnAnimal{AnimalSpecies::cow, at},
                SetPlayerSlot{who, 36, {items::wheat, 3}}, SetPlayerSlot{who, 37, bucket},
                bucket_only, use, PlayerResume{who, 1}, feed_only, use, use});
        auto inv = w.server->player(who).value();
        require(inv.slots[36] == ItemStack{items::wheat, 2} && inv.slots[37] == milk && inv.avatar->held == 1 &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 3, "only the requested actions succeeded");
        const auto& cow = w.saved.state.overworld().entities.front().animal();
        require(cow.love_cause == who && cow.timers.in_love == 599, "feed before switching to a bucket");
        w.recover();
        constexpr PlayerUseAnimal sheep{who, {2}, 0, true}, chicken{who, {3}, 1, true};
        w.step({SpawnAnimal{AnimalSpecies::sheep, at, -400}, SpawnAnimal{AnimalSpecies::chicken, at, 0, 0, 6800},
                SetPlayerSlot{who, 37, bucket}, SetPlayerSlot{who, offhand_slot, {items::wheat_seeds, 2}},
                sheep, PlayerResume{who, 0}, sheep, sheep, chicken, chicken});
        inv = w.server->player(who).value();
        const auto& live = w.saved.state.overworld().entities;
        require(inv.slots[36].empty() && inv.slots[37] == bucket && inv.slots[offhand_slot] == ItemStack{items::wheat_seeds, 1},
                "two servings for the juvenile and one for the adult chicken");
        require(live.at(1).animal().timers.age == -339 && live.at(1).animal().forced_age == 60 &&
                live.at(2).animal().timers.in_love == 599 && live.at(2).animal().love_cause == who &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 2, "each use sees previous changes");
        w.recover();
        w.step({SetPlayerSlot{who, 36, wheat}, SetPlayerSlot{who, offhand_slot, bucket}, chicken,
                SetPlayerSlot{who, 36, named(items::wheat, 1, "custom", 0, w.bundle.protocol)}, sheep});
        inv = w.server->player(who).value();
        require(inv.slots[36].count == 1 && inv.slots[offhand_slot] == bucket &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 2, "no other hand or custom food fallback");
        w.recover();
    }
}

CIRCUIT_TEST("feeding controlled and stationary cows recovers a single birth and a feedable calf") {
    constexpr Vec3 feet{8.5, 1, 6.5};
    constexpr SpawnAnimal active{AnimalSpecies::cow, {8.5, 1, 4.5}, 0, 0, {}, true};
    constexpr SpawnAnimal still{AnimalSpecies::cow, {9.5, 1, 4.5}};
    constexpr PlayerUseAnimal first{who, {1}, 0, true}, second{who, {2}, 0, true}, calf{who, {3}, 0, true};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, {}, portal_rules);
        w.step({SetGameRule{"doMobLoot", 0}, PlayerPresence{who, feet}, PlayerMode{who, 0},
                active, still, SetPlayerSlot{who, 36, {items::wheat, 4}}, first, first, second});
        const auto& adults = w.saved.state.overworld().entities;
        require(adults.size() == 2 && adults.front().has_cow_activity() && !adults.back().has_cow_activity() &&
                adults.front().animal().activity.target == adults.back().uuid &&
                adults.front().animal().timers.in_love == 599 && adults.back().animal().timers.in_love == 599,
                "only the controlled cow can start courtship");
        require(of_kind(w.oracle->trace(), TraceKind::animal_love_started).size() == 2 &&
                w.server->player(who)->slots[36] == ItemStack{items::wheat, 2}, "one accepted serving per adult");
        w.recover();
        for (int n = 1; n < 32; ++n) w.step();
        w.recover();
        for (int n = 32; n < 59; ++n) w.step();
        const auto& group = w.saved.state.overworld().entities;
        require(group.size() == 3 && group[2].animal().activity.origin == animal::CowOrigin::born &&
                group[2].animal().timers.age == -24000 && group[0].animal().timers.age == 5999 &&
                group[1].animal().timers.age == 5999, "birth on the 59th turn with mob loot disabled");
        w.recover();
        w.step({first, second, calf});
        const auto& child = w.saved.state.overworld().entities[2].animal();
        require(child.timers.age == -21599 && child.forced_age == 2400 &&
                w.server->player(who)->slots[36] == ItemStack{items::wheat, 1},
                "only the calf accepts wheat during cooldown");
        w.recover();
    }
}

CIRCUIT_TEST("a crash in an open command batch admits one controlled cow without replaying earlier inputs twice") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, {}, portal_rules);
        const auto snapshot = w.saved;
        const TickInput input{snapshot.state.time + 1, w.admit({
            SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 4.5}, 0, 600, {}, true},
            SpawnAnimal{AnimalSpecies::cow, {9.5, 1, 4.5}, 0, 600}})};
        MemoryFilesystem fs;
        const Path path{"/open-cow"};
        const auto mode = storage::WalMode::prefixes;
        storage::WorldDirectory writer(fs, path, id, snapshot.rules_id, ns, mode);
        writer.checkpoint_columns(snapshot).value();
        require(!writer.append_prefix(input), "an ordinary log cannot record a partial tick");
        auto live = runtime::server_engine_factory()(w.bundle, 13, w.options, &snapshot.state);
        writer.checkpoint_with_prefix(snapshot, input).value();
        const auto result = live->apply_command_prefix(input.commands);
        require(result.target == input.tick && live->time() == snapshot.state.time, "the entity phase is still pending");
        live->advance({});
        auto disk = fs.crashed();
        storage::WorldDirectory reader(disk, path, id, snapshot.rules_id, ns, mode);
        const auto recovered = reader.recover().value().value();
        require(recovered.inputs == std::vector<TickInput>{input} && reader.last_tick() == input.tick,
                "exactly one merged tick in the recovered prefix");
        auto restored = runtime::server_engine_factory()(w.bundle, 13, w.options, &recovered.checkpoint.state);
        restored->advance(recovered.inputs.front().commands);
        const auto state = restored->dump();
        require(state == live->dump() && state.next_entity_id == 3 &&
                state.overworld().entities.front().animal().activity.target == state.overworld().entities.back().uuid,
                "same two identities, courtship and timers");
    }
}

CIRCUIT_TEST("the cow extension rejects a mixed unsupported batch before clocks, saves or identity allocation") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        Actions w(id, {}, rules);
        const auto before = w.saved.state;
        SpawnAnimal cow{AnimalSpecies::cow, {8.5, 1, 4.5}, 0, 0, {}, true};
        if (rules == portal_rules) cow.age = -1;
        const TickInput invalid{before.time + 1, w.admit({SetDayTime{1000}, cow})};
        require(!w.writer.append(invalid, true) && w.writer.last_tick() == before.time, "no invalid WAL input");
        for (auto make : {runtime::strict_engine_factory(), runtime::server_engine_factory(),
                          circuit::oracle::oracle_engine_factory()}) {
            auto fresh = make(w.bundle, 13, w.options, &before);
            bool rejected = false;
            try { fresh->apply_command_prefix(invalid.commands); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected && fresh->dump() == before, "prefix rejected without side effects");
            rejected = false;
            try { fresh->advance(invalid.commands); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected && fresh->dump() == before, "batch rejected without side effects");
        }
        w.recover();
    }
}

CIRCUIT_TEST("one history distinguishes stationary animals, ordinary drops, controlled cows and gravity-free summons") {
    constexpr SpawnAnimal stationary{AnimalSpecies::cow, {3.5, 1, 5.5}};
    constexpr SpawnAnimal active{AnimalSpecies::cow, {5.5, 1, 5.5}, 0, 0, {}, true};
    const SpawnItem falling{{2.5, 8, 2.5}, {}, {items::coal, 1}, 10, 3, true};
    const SpawnItem floating{{7.5, 8, 2.5}, {}, {items::coal, 1}, 17, 5, true, true};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions old(id);
        const auto first = old.saved.state;
        const TickInput batch{first.time + 1, old.admit({stationary, falling, active, floating})};
        const TickInput only_gravity{first.time + 1, old.admit({stationary, falling, floating})};
        for (const auto* unsupported : {&batch, &only_gravity}) {
            require(!old.writer.append(*unsupported, true) && old.writer.last_tick() == first.time,
                    "no early commands in an unsupported WAL entry");
            bool refused = false;
            try { old.server->advance(unsupported->commands); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused && old.server->dump() == first, "no early commands or allocated identities");
        }
        old.recover();
        Actions w(id, {}, portal_rules);
        w.step({stationary, falling, active, floating});
        const auto state = w.saved.state;
        const auto& live = state.overworld().entities;
        require(live.size() == 4 && !live[0].has_cow_activity() && live[2].has_cow_activity() &&
                live[1].position.y < falling.position.y && live[1].velocity.y < 0 && !live[1].gravity_free_item() &&
                live[3].gravity_free_item() && live[3].position == floating.position && live[3].velocity == Vec3{} &&
                live[3].item().age == 6 && live[3].item().pickup_delay == 16, "independent origins and physics");
        w.recover();
        w.step();
        w.recover();
        require(w.saved.state.overworld().entities[3].position == floating.position, "the airborne stack remains stationary");
        MemoryFilesystem disk;
        const Path path{"/mixed"};
        storage::WorldDirectory writer(disk, path, id, w.saved.rules_id, ns);
        writer.checkpoint_columns(w.saved).value();
        auto crashed = disk.crashed();
        storage::WorldDirectory reopened(crashed, path, id, w.saved.rules_id, ns);
        require(reopened.recover().value().value().checkpoint == w.saved, "both column extensions survive one index");
    }
}

CIRCUIT_TEST("drop merging preserves gravity and identity of the winning stack in either insertion order") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool reverse : {false, true}) for (bool weightless : {false, true}) {
        Actions w(id, {}, portal_rules);
        const SpawnItem large{{2.5, 1, 2.5}, {}, {items::coal, 5}, 0, 10, true, weightless};
        const SpawnItem small{{2.5, 1, 2.5}, {}, {items::coal, 2}, 0, 10, true, !weightless};
        w.step({reverse ? small : large, reverse ? large : small});
        const auto survivor = w.saved.state.overworld().entities.at(reverse ? 1 : 0);
        for (int n = 1; n < 40; ++n) w.step();
        const auto& out = w.saved.state.overworld().entities;
        require(out.size() == 1 && out.front().id == survivor.id && out.front().uuid == survivor.uuid &&
                out.front().gravity_free_item() == weightless && out.front().item().stack == ItemStack{items::coal, 7},
                "combining counts never transfers the absorbed stack's gravity flag");
        w.recover();
    }
}

CIRCUIT_TEST("an airborne summon keeps its launch motion and its gravity flag through an End crossing") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, {}, portal_rules);
        w.step({place({8, 6, 8}, registry_block("end_portal")),
                SpawnItem{{8.5, 6.5, 8.5}, {0.125, 0, 0}, {items::coal, 1}, 10, 10, true, true}});
        const auto before = w.saved.state.overworld().entities.front();
        require(before.gravity_free_item() && before.position == Vec3{8.625, 6.5, 8.5} &&
                before.item().portal.pending && before.velocity.x > 0, "motion and pending contact are independent");
        w.recover();
        w.step();
        const auto& arrival = w.saved.state.level(DimensionId::the_end).entities;
        require(arrival.size() == 1 && arrival.front().uuid == before.uuid && arrival.front().gravity_free_item() &&
                !arrival.front().item().portal.pending && arrival.front().item().portal.cooldown > 0 &&
                arrival.front().velocity.y == 0, "the End transfer carries the flag");
        w.recover();
    }
}
} // namespace
