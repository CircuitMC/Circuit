// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../rules/rule_stub.hpp"
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/rules.hpp>
#include "format_records.hpp"
#include "memory_fs.hpp"
#include <circuit/contracts/animal_strike.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/wool.hpp>
#include <circuit/gameplay/bow.hpp>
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

    void step(std::vector<CommandBody> bodies = {}, DimensionId dimension = ow) {
        const TickInput input{oracle->time() + 1, admit(std::move(bodies), [dimension](std::size_t) { return dimension; })};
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
        actor.game_mode = 2; // No adventure actions in a v14 world.
        attempt(&poses);
        actor.game_mode = 3; // Presence alone cannot override the avatar.
        attempt(&poses);
        actor.game_mode = 255;
        attempt(&poses);
        actor.game_mode = 0;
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

CIRCUIT_TEST("pig feeding follows the live hand through growth, courtship, cooldown and WAL replay") {
    constexpr Vec3 feet{8.5, 1, 6.5};
    constexpr SpawnAnimal fixed{.species = AnimalSpecies::pig, .position = {8.5, 1, 4.5}, .controlled_livestock = true};
    constexpr SpawnAnimal still{.species = AnimalSpecies::pig, .position = {9.5, 1, 4.5}};
    constexpr PlayerUseAnimal first{who, {1}, 0, true}, second{who, {2}, 1, true}, piglet{who, {3}, 0, true};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions old(id);
        const auto initial = old.saved.state;
        const TickInput rejected{initial.time + 1, old.admit({PlayerPresence{who, feet}, still})};
        require(!old.writer.append(rejected, true) && old.writer.last_tick() == initial.time,
                "a stationary pig cannot enter an old log");
        bool refused = false;
        try { old.server->advance(rejected.commands); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused && old.server->dump() == initial, "reject the whole batch before mutation");
        old.recover();
        Actions w(id, {}, portal_rules);
        w.step({SetGameRule{"doMobLoot", 0}, PlayerPresence{who, feet}, PlayerMode{who, 0}, fixed, still,
                SetPlayerSlot{who, 36, {items::wheat, 1}}, first,
                SetPlayerSlot{who, 36, {items::golden_carrot, 1}}, first,
                SetPlayerSlot{who, 36, {items::poisonous_potato, 1}}, first,
                SetPlayerSlot{who, 36, {items::carrot, 3}}, first, first,
                SetPlayerSlot{who, offhand_slot, {items::potato, 3}}, second});
        const auto& adults = w.saved.state.overworld().entities;
        require(adults.size() == 2 && adults[0].animal().activity.target == adults[1].uuid &&
                adults[0].animal().timers.in_love == 599 && adults[1].animal().timers.in_love == 599 &&
                adults[0].animal().love_cause == who && adults[1].animal().love_cause == who,
                "only accepted foods start courtship");
        require(w.server->player(who)->slots[36] == ItemStack{items::carrot, 2} &&
                w.server->player(who)->slots[offhand_slot] == ItemStack{items::potato, 2} &&
                of_kind(w.oracle->trace(), TraceKind::animal_love_started).size() == 2, "one serving per willing adult");
        w.recover();
        for (int n = 1; n < 59; ++n) w.step();
        w.recover();
        const auto& family = w.saved.state.overworld().entities;
        require(family.size() == 3 && family[2].kind == EntityKind::pig &&
                family[2].animal().timers.age == -24000 && family[2].animal().activity.origin == animal::CowOrigin::born,
                "one piglet and no orb with loot disabled");
        w.step({SetPlayerSlot{who, 36, {items::beetroot, 3}}, first, second, piglet});
        const auto& young = w.saved.state.overworld().entities[2].animal();
        require(young.timers.age == -21599 && young.forced_age == 2400 &&
                w.server->player(who)->slots[36] == ItemStack{items::beetroot, 2} &&
                w.server->player(who)->slots[offhand_slot] == ItemStack{items::potato, 2},
                "only the young animal consumes beetroot while the parents cool down");
        w.recover();
    }
}

CIRCUIT_TEST("adventure players spend the live hand to milk, feed and shear after recovery") {
    constexpr Vec3 feet{8.5, 1, 6.5}, at{8.5, 1, 4.5};
    const ItemStack bucket{items::bucket, 1}, milk{items::milk_bucket, 1};
    constexpr PlayerUseAnimal cow{who, {1}, 0, true}, sheep{who, {2}, 1, true};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(game, {}, portal_rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 2, true}, SpawnAnimal{AnimalSpecies::cow, at},
                SpawnAnimal{AnimalSpecies::sheep, at}, SpawnAnimal{AnimalSpecies::chicken, at, 0, 0, 6800},
                SpawnAnimal{AnimalSpecies::pig, at}, SetPlayerSlot{who, hotbar_first, bucket},
                SetPlayerSlot{who, offhand_slot, {items::shears, 1}}});
        w.recover();
        w.step({cow, sheep, sheep});
        const auto used = w.server->player(who).value();
        require(used.avatar->game_mode == 2 && used.slots[hotbar_first] == milk &&
                used.slots[offhand_slot] == ItemStack{items::shears, 1, 1} &&
                w.saved.state.overworld().entities.at(1).animal().sheared &&
                of_kind(w.server->events(), TraceKind::sheep_sheared).size() == 1,
                "one bucket exchanged and one point of wear across two shearing attempts");
        w.recover();
        w.step({SetPlayerSlot{who, hotbar_first, {items::wheat, 3}}, cow,
                SetPlayerSlot{who, offhand_slot, {items::wheat_seeds, 1}}, PlayerFeedAnimal{who, {3}, 1}});
        const auto fed = w.server->player(who).value();
        require(fed.slots[hotbar_first] == ItemStack{items::wheat, 2} && fed.slots[offhand_slot].empty() &&
                of_kind(w.server->events(), TraceKind::animal_love_started).size() == 2,
                "both the hand-aware command and the direct feeding action consume one item");
        w.recover();
        const PlayerUseAnimal pig{who, {4}, 0, true};
        w.step({SetPlayerSlot{who, hotbar_first, {items::carrot, 2}}, PlayerMode{who, 3}, pig,
                PlayerMode{who, 2, true}, pig, pig});
        require(w.server->player(who)->slots[hotbar_first] == ItemStack{items::carrot, 1} &&
                of_kind(w.server->events(), TraceKind::animal_love_started).size() == 1 &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 2,
                "a spectator cannot act and a second serving is refused");
        w.step({PlayerPresence{who, {8.5, 1, 11.5}}, SetPlayerSlot{who, hotbar_first, bucket}, cow});
        require(w.server->player(who)->slots[hotbar_first] == bucket &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 1,
                "adventure uses the shorter reach");
        w.step({PlayerMode{who, 1}, cow});
        require(w.server->player(who)->slots[hotbar_first] == bucket &&
                of_kind(w.oracle->trace(), TraceKind::command_rejected).empty(), "creative retains the longer reach");
        w.recover();
    }
}

CIRCUIT_TEST("a sheep takes dye once from the selected hand and yields matching wool after recovery") {
    constexpr Vec3 feet{8.5, 1, 6.5}, at{8.5, 1, 4.5};
    constexpr PlayerUseAnimal main{who, {1}, 0, true}, off{who, {1}, 1, true};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(game, {}, portal_rules);
        SpawnAnimal sheep{AnimalSpecies::sheep, at};
        sheep.wool_color = 1;
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, sheep, SetPlayerSlot{who, 36, {items::red_dye, 3}},
                SetPlayerSlot{who, 45, {items::blue_dye, 1}}});
        require(w.server->entity(ow, {1})->animal().wool_color == 1, "initial orange coat");
        w.recover();
        auto split = runtime::server_engine_factory()(w.bundle, 13, w.options, &w.saved.state);
        w.step({main, main, off});
        const auto& inputs = w.journal.back().commands;
        const auto first = split->apply_command_prefix({inputs.at(0)});
        const auto repeated = split->apply_command_prefix({inputs.at(1)});
        const auto changed = split->apply_command_prefix({inputs.at(2)});
        require(first.events.size() == 4 && first.events[1].kind == TraceKind::sheep_dyed &&
                first.events[1].a == 1 && first.events[1].b == who.hi && first.events[1].c == who.lo &&
                first.events[1].pos == block_of(at) && first.events[2].kind == TraceKind::sheep_wool_changed &&
                first.events[2].a == 1 && first.events[2].b == 14 && first.events[2].c == 1 &&
                first.events[3].kind == TraceKind::player_slot_changed && changed.events.size() == 4 &&
                changed.events[1].kind == TraceKind::sheep_dyed && changed.events[2].kind == TraceKind::sheep_wool_changed &&
                changed.events[2].b == 11 && changed.events[2].c == 14, "two successful dyes");
        require(repeated.events.size() == 1 && repeated.events[0].kind == TraceKind::command_rejected &&
                repeated.slots.empty(), "no duplicated sound or cost");
        split->advance({});
        require(split->dump() == w.saved.state && w.server->entity(ow, {1})->animal().wool_color == 11 &&
                w.server->player(who)->slots[36] == ItemStack{items::red_dye, 2} &&
                w.server->player(who)->slots[45].empty(), "blue from the last offhand item");
        w.recover();
        w.step({SetPlayerSlot{who, 45, {items::shears, 1}}, off, main});
        const auto& actors = w.saved.state.overworld().entities;
        require(actors.size() >= 2 && actors[0].animal().sheared && actors[0].animal().wool_color == 11 &&
                actors[1].item().stack == ItemStack{items::blue_wool, 1} &&
                of_kind(w.server->events(), TraceKind::sheep_dyed).empty() &&
                w.server->player(who)->slots[36] == ItemStack{items::red_dye, 2}, "cannot dye a shorn coat");
        w.recover();
    }
}

CIRCUIT_TEST("dyes respect age-independent color changes, mode, reach and the original hand contract") {
    constexpr Vec3 feet{8.5, 1, 6.5}, at{8.5, 1, 4.5};
    constexpr PlayerUseAnimal main{who, {1}, 0, true};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {portal_rules, player_rules}) {
        Actions w(game, {}, rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SpawnAnimal{AnimalSpecies::sheep, at, -200},
                SpawnAnimal{AnimalSpecies::cow, at}, SpawnAnimal{AnimalSpecies::sheep, {0.5, 1, 0.5}},
                SetPlayerSlot{who, 36, {items::purple_dye, 3}}});
        w.step({PlayerUseAnimal{who, {1}}, PlayerFeedAnimal{who, {1}}, PlayerUseAnimal{who, {2}, 0, true},
                PlayerUseAnimal{who, {3}, 0, true}});
        require(of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 4 &&
                w.server->player(who)->slots[36].count == 3, "not milk, food, cattle or remote");
        w.step({main});
        const bool enabled = rules == portal_rules;
        require(w.server->entity(ow, {1})->animal().wool_color == (enabled ? 10 : 0) &&
                w.server->player(who)->slots[36].count == (enabled ? 2 : 3), "juvenile profile and history");
        w.recover();
        if (!enabled) continue;
        w.step({PlayerMode{who, 1}, SetPlayerSlot{who, 36, {items::pink_dye, 1}}, main});
        require(w.server->entity(ow, {1})->animal().wool_color == 6 &&
                w.server->player(who)->slots[36] == ItemStack{items::pink_dye, 1}, "creative keeps the dye");
        w.step({PlayerMode{who, 2, true}, SetPlayerSlot{who, 36, {items::white_dye, 1}}, main});
        require(!w.server->entity(ow, {1})->animal().wool_color && w.server->player(who)->slots[36].empty(),
                "adventure consumes white dye");
        w.recover();
    }
}

CIRCUIT_TEST("a dispenser shears a colored adult without changing the underlying coat") {
    constexpr BlockPos device{7, 1, 4};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(game, {}, portal_rules);
        SpawnAnimal sheep{AnimalSpecies::sheep, {8.5, 1, 4.5}};
        sheep.wool_color = 13;
        w.step({place(device, blocks::dispenser(Direction::east)), InsertItem{device, 0, {items::shears, 1}},
                sheep, place({6, 1, 4}, blocks::redstone_block())});
        w.step();
        w.step();
        w.recover();
        w.step();
        const auto& actors = w.saved.state.overworld().entities;
        require(actors.size() >= 2 && actors[0].animal().sheared && actors[0].animal().wool_color == 13 &&
                actors[1].item().stack == ItemStack{items::green_wool, 1} &&
                block_entity_at(w.saved.state, device)->slots[0] == ItemStack{items::shears, 1, 1}, "green on pulse four");
        w.recover();
    }
}

CIRCUIT_TEST("only the current v15 hand can shear a live adult, once, even across a prefix and recovery") {
    constexpr Vec3 feet{8.5, 1, 6.5}, at{8.5, 1, 4.5};
    constexpr PlayerUseAnimal cut{who, {1}, 0, true};
    const ItemStack tool{items::shears, 1};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        Actions w(id, {}, rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SpawnAnimal{AnimalSpecies::sheep, at},
                SpawnAnimal{AnimalSpecies::sheep, at, -200}, SpawnAnimal{AnimalSpecies::cow, at},
                SetPlayerSlot{who, 36, tool}});
        w.step({PlayerUseAnimal{who, {1}}, PlayerFeedAnimal{who, {1}}, PlayerUseAnimal{who, {1}, 1, true},
                PlayerUseAnimal{who, {2}, 0, true}, PlayerUseAnimal{who, {3}, 0, true}});
        require(of_kind(w.oracle->trace(), TraceKind::command_rejected).size() == 5 &&
                w.saved.state.overworld().sequences.empty() && w.server->player(who)->slots[36] == tool,
                "no legacy, empty, juvenile or wrong-species cut");
        w.recover();
        auto split = runtime::server_engine_factory()(w.bundle, 13, w.options, &w.saved.state);
        w.step({cut, cut});
        const auto& inputs = w.journal.back().commands;
        const auto first = split->apply_command_prefix({inputs[0]});
        const auto repeat = split->apply_command_prefix({inputs[1]});
        // Shears on a shorn adult count as a use (progress/interaction_items); they cut and wear nothing.
        require((rules == portal_rules || (repeat.events.size() == 1 && repeat.events.front().kind == TraceKind::command_rejected)) &&
                std::ranges::none_of(repeat.events, [](const auto& e) {
                    return e.kind == TraceKind::sheep_sheared || e.kind == TraceKind::entity_spawned;
                }) && repeat.slots.empty(), "no duplicate delivery or wear");
        split->advance({});
        require(split->dump() == w.saved.state, "split and continuous shearing agree");
        if (rules == player_rules) {
            require(first.events.size() == 1 && first.events.front().kind == TraceKind::command_rejected &&
                    !w.saved.state.overworld().entities.front().animal().sheared &&
                    w.saved.state.overworld().sequences.empty(), "v14 histories keep their original meaning");
            continue;
        }
        require(first.events.size() >= 4 && first.events[1].kind == TraceKind::sheep_sheared &&
                first.events[1].a == 1 && first.events[1].b == who.hi && first.events[1].c == who.lo &&
                first.events[2].kind == TraceKind::entity_spawned &&
                first.events.back().kind == TraceKind::player_slot_changed && first.slots.size() == 1,
                "actor before wool, then the changed slot");
        const auto& group = w.saved.state.overworld().entities;
        require(group.size() == 4 && group.front().animal().sheared && group[3].kind == EntityKind::item &&
                group[3].item().stack == ItemStack{items::white_wool, 1} &&
                group[3].item().age == 1 && group[3].item().pickup_delay == 9, "one post-command wool turn");
        w.recover();
        w.step({cut});
        require(w.server->player(who)->slots[36] == ItemStack{items::shears, 1, 1} &&
                of_kind(w.oracle->trace(), TraceKind::sheep_sheared).empty(), "the coat stays cut after reload");
        w.recover();
    }
}

CIRCUIT_TEST("worn offhand shears break in survival and creative does not consume them") {
    constexpr Vec3 feet{8.5, 1, 6.5}, at{8.5, 1, 4.5};
    constexpr PlayerUseAnimal use{who, {1}, 1, true};
    const ItemStack tool{items::shears, 1, 237};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool creative : {false, true}) {
        Actions w(id, {}, portal_rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 3}, SetGameRule{"doMobLoot", 0},
                SpawnAnimal{AnimalSpecies::sheep, at, 300}, SetPlayerSlot{who, offhand_slot, tool}, use});
        require(w.saved.state.overworld().sequences.empty(), "spectator does not roll");
        w.step({PlayerMode{who, static_cast<std::uint8_t>(creative)}, SetPlayerSlot{who, offhand_slot, tool}, use});
        const auto& l = w.saved.state.overworld();
        require(l.entities.size() == 2 && l.entities.front().animal().sheared &&
                l.entities.back().item().stack == ItemStack{items::white_wool, 1} && l.sequences.size() == 1,
                "breeding cooldown and disabled death loot still permit shearing");
        require(w.server->player(who)->slots[offhand_slot] == (creative ? tool : ItemStack{}), "tool survival");
        w.recover();
    }
}

CIRCUIT_TEST("a powered dispenser shears one adult after four ticks or leaves the tool alone") {
    constexpr BlockPos device{7, 1, 4};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules})
        for (int age : {-20, 0}) {
            Actions w(id, {}, rules);
            const ItemStack tool{items::shears, 1, 237};
            const auto start = w.saved.state.time;
            w.step({place(device, blocks::dispenser(Direction::east)), InsertItem{device, 0, tool},
                    SpawnAnimal{AnimalSpecies::sheep, {8.5, 1, 4.5}, age}, place({6, 1, 4}, blocks::redstone_block())});
            // The command batch closes the first powered tick.
            w.step();
            w.step();
            require(w.saved.state.time == start + 3 && block_entity_at(w.saved.state, device)->slots[0] == tool &&
                    w.saved.state.overworld().sequences.empty(), "the pending pulse preserves the tool and roll");
            w.recover();
            w.step();
            const auto& level = w.saved.state.overworld();
            const auto event = of_kind(w.server->events(), TraceKind::sheep_sheared);
            const bool cuts = rules == portal_rules && age == 0;
            require(w.saved.state.time == start + 4 && level.entities.front().animal().sheared == cuts &&
                    block_entity_at(w.saved.state, device)->slots[0] == (cuts ? ItemStack{} : tool), "one wear on success");
            if (cuts) {
                require(event.size() == 1 && event[0].a == 1 && !event[0].b && !event[0].c &&
                        level.entities.size() == 2 && level.entities[1].item().pickup_delay == 9 &&
                        level.entities[1].item().age == 1, "a dispenser has no player key");
            } else require(event.empty() && level.sequences.empty(), "legacy or immature sheep are untouched");
            w.recover();
        }
}

CIRCUIT_TEST("adventure checks the source for an empty bucket and the support for pouring") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    constexpr BlockPos stone{8, 2, 7}, water{8, 2, 6};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t slot : {36, 45}) {
        Actions w(id, {}, portal_rules);
        const auto hand = [&] { return w.server->player(who)->slots[slot]; };
        const auto equip = [&](std::uint16_t item, std::uint8_t block) {
            std::vector<std::byte> value{std::byte{1}, std::byte{1}, std::byte{2}, std::byte{block}, std::byte{0}, std::byte{0}};
            if (w.bundle.protocol == 769) value.push_back(std::byte{1});
            else value.resize(8);
            ItemStack s{item, 1};
            if (block) s.components = ComponentPatch::make(w.bundle.protocol, {{11, std::move(value)}}, {}, {});
            return SetPlayerSlot{who, slot, s};
        };
        const PlayerUseItem use{who, slot, feet, 0, 0, 4.5, true, {}, true};
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 2, true}, command(stone, blocks::stone())});
        for (auto block : {0, 35}) {
            w.step({equip(items::water_bucket, block), use});
            require(hand().item == items::water_bucket && w.server->block(ow, water) == blocks::air() &&
                    of_kind(w.server->events(), TraceKind::command_rejected).size() == 1, "missing or unrelated support");
        }
        w.step({equip(items::water_bucket, 1), use});
        require(hand() == ItemStack{items::bucket, 1} && w.server->block(ow, water) == blocks::water_source(),
                "pour beside the authorized block");
        w.recover();
        for (auto block : {0, 1}) {
            w.step({equip(items::bucket, block), use});
            require(hand().item == items::bucket && w.server->block(ow, water) == blocks::water_source() &&
                    of_kind(w.server->events(), TraceKind::command_rejected).size() == 1, "wrong source");
        }
        w.step({equip(items::glass_bottle, 1), use});
        const std::uint16_t type = w.bundle.protocol == 769 ? 41 : 42;
        std::vector<std::byte> value(5);
        value[0] = std::byte{1};
        const ItemStack bottle{items::potion, 1, 0, ComponentPatch::make(w.bundle.protocol, {{type, value}}, {}, {})};
        require(hand() == bottle && w.server->block(ow, water) == blocks::water_source(), "water bottle ignores can_place_on");
        w.step({equip(items::bucket, 35), use});
        require(hand() == ItemStack{items::water_bucket, 1} && w.server->block(ow, water) == blocks::air(), "take from authorized source");
        w.recover();
    }
}

CIRCUIT_TEST("adventure glass bottles preserve a water source and reset a full hive without combs") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    constexpr BlockPos source{8, 2, 6}, target{8, 2, 5};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, {}, portal_rules);
        const PlayerUseItem use{who, 36, feet, 0, 0, 4.5, true, {}, true};
        const PlayerUse collect{who, 45, target, Direction::north, Direction::north, Direction::north, false, true, 3, 3};
        const auto hive = [](const char* level) {
            return registry_block("beehive", {{"facing", "north"}, {"honey_level", level}});
        };
        const ItemStack empty{items::glass_bottle, 2};
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 2, true}, command(target, hive("5")),
                command(source, blocks::water_source()), SetPlayerSlot{who, 36, empty}, SetPlayerSlot{who, 45, empty}, use});
        require(w.server->player(who)->slots[36] == empty, "solid first collision");
        w.step({collect});
        require(w.server->player(who)->slots[45] == ItemStack{items::glass_bottle, 1} && w.server->block(ow, target) == hive("0") &&
                w.saved.state.next_entity_id == 1, "partial stack consumed in off hand without a drop");
        const auto has = [&](std::uint16_t item) {
            const auto inv = w.server->player(who).value();
            return std::ranges::count_if(inv.slots, [&](const ItemStack& s) { return s.item == item && s.count == 1; });
        };
        require(has(items::honey_bottle) == 1, "one honey bottle");
        w.step({command(target, blocks::air()), use});
        require(w.server->player(who)->slots[36] == ItemStack{items::glass_bottle, 1} &&
                has(items::potion) == 1 && w.server->block(ow, source) == blocks::water_source(), "single bottle inserted");
        w.step({PlayerMode{who, 1}, PlayerUseItem{who, 36, feet, 0, 0, 5.0, false, {}, true}});
        require(w.server->player(who)->slots[36] == ItemStack{items::glass_bottle, 1} && has(items::potion) == 1,
                "creative does not duplicate water bottles");
        w.recover();
    }
}

CIRCUIT_TEST("a world default mode is global and independent of player modes across checkpoint and WAL recovery") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, {}, portal_rules);
        const auto unset = w.saved;
        require(!w.server->globals().default_game_mode && storage::encode_checkpoint(unset).at(11) == std::byte{55},
                "original layout");
        w.step({SetDefaultGameMode{0}});
        auto no_default = w.saved.state;
        no_default.default_game_mode.reset();
        require(w.server->globals().default_game_mode == 0 && w.oracle->globals().default_game_mode == 0 &&
                digest(w.saved.state) != digest(no_default) && !first_difference(w.saved.state, no_default).empty(),
                "explicit survival differs from fallback");
        require(storage::encode_checkpoint(w.saved).at(11) == std::byte{89}, "marked header");
        w.recover();
        w.step({PlayerPresence{who, {8.5, 1, 3.5}}, PlayerMode{who, 2, true}, SetDefaultGameMode{3}, SetDefaultGameMode{1}});
        const auto both = storage::encode_checkpoint(w.saved);
        require(w.server->globals().default_game_mode == 1 && w.server->player(who)->avatar->game_mode == 2 &&
                markers_beside_avatars(both) == std::vector{113, 89, 88}, "last command wins without touching an avatar");
        w.recover();
        w.step({SetDefaultGameMode{2}});
        w.recover();
        for (bool legacy : {false, true}) {
            auto invalid = unset;
            if (legacy) invalid.rules_id = player_rules;
            invalid.state.default_game_mode = legacy ? 2 : 4;
            const auto& b = **BundleRegistry::select_for_replay(id, invalid.rules_id);
            const auto rejects = [](auto f) {
                try { f(); }
                catch (const std::invalid_argument&) { return true; }
                return false;
            };
            require(rejects([&] { (void)storage::encode_checkpoint(invalid); }) &&
                    rejects([&] { (void)runtime::server_engine_factory()(b, 13, w.options, &invalid.state); }) &&
                    rejects([&] { (void)circuit::oracle::oracle_engine_factory()(b, 13, w.options, &invalid.state); }),
                    "default game mode is v15 only and has four values");
        }
    }
}

CIRCUIT_TEST("a forced mode can change on the death screen without creating a presence or replaying drops") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, {}, portal_rules);
        constexpr Vec3 feet{8.5, 1, 3.5};
        const auto changed = [](std::uint8_t mode) { return PlayerMode{who, mode, false, true}; };
        const auto avatar = [&] { return *w.server->player(who)->avatar; };
        w.step({changed(3)});
        require(!w.server->player(who) && of_kind(w.server->events(), TraceKind::command_rejected).size() == 1,
                "no fabricated player");
        w.step({PlayerPresence{who, feet}, changed(2), SetPlayerSlot{who, 36, {items::stone, 2}}});
        require(avatar().game_mode == 2 && !avatar().living.dead, "online override");
        w.step({PlayerHurt{who, 1000, static_cast<std::uint8_t>(Harm::kill)}});
        const auto after_death = w.saved.state.next_entity_id;
        require(avatar().living.dead && after_death > 1 && w.saved.state.overworld().presences.empty(), "death and drop");
        w.step({PlayerMode{who, 0}});
        require(avatar().game_mode == 2 && of_kind(w.server->events(), TraceKind::command_rejected).size() == 1,
                "ordinary command still needs a presence");
        w.step({changed(3), changed(1)});
        require(avatar().game_mode == 1 && avatar().living.dead && avatar().living.health == 0 &&
                w.saved.state.next_entity_id == after_death && w.saved.state.overworld().presences.empty(),
                "last override wins without another drop");
        w.recover();
        w.step({PlayerRespawn{who, feet}});
        require(avatar().game_mode == 1 && !avatar().living.dead && w.saved.state.overworld().presences.size() == 1,
                "manual respawn inherits the override");
        w.step({PlayerPresence{who, feet, false, false}, changed(2)});
        require(avatar().game_mode == 1 && of_kind(w.server->events(), TraceKind::command_rejected).size() == 1,
                "an ordinary disconnection is not a death screen");
        w.recover();
    }
}

CIRCUIT_TEST("a released bow consumes the live arrow and wear once and preserves the shot through the journal") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    const ItemStack bow{items::bow, 1}, arrows{items::arrow, 2};
    const auto check = [&](const char* id, std::uint8_t hand, bool grounded) {
        Actions w(id, {}, portal_rules);
        const auto other = static_cast<std::uint8_t>(hand == 36 ? 45 : 36);
        const auto release = [&](std::uint16_t ticks) { return PlayerBow{who, hand, ticks, 0, 0, 4198}; };
        const auto slot = [&](std::uint8_t idx) { return w.server->player(who)->slots[idx]; };
        // The fixture has a floor at y=0. Joining at y=1 alone does not
        // report a landing. Keep both histories at the same coordinates.
        std::vector<CommandBody> setup{PlayerPresence{who, feet}, PlayerMode{who, 0}};
        if (grounded) setup.push_back(PlayerMove{who, feet, 0, 0, true});
        setup.insert(setup.end(), {SetPlayerSlot{who, hand, bow}, SetPlayerSlot{who, other, arrows},
                                   SetPlayerSlot{who, 9, arrows}, release(0), release(2)});
        w.step(std::move(setup));
        require(w.saved.state.next_entity_id == 1 && slot(hand) == bow && slot(other) == arrows,
                "short draw leaves the inventory and entity sequence alone");
        w.step({release(3)});
        const auto partial = w.server->appearance(ow, {1}).value();
        require(partial.kind == EntityKind::arrow && partial.seeded && partial.arrow().shot &&
                partial.arrow().shot->owner == who && !partial.arrow().shot->critical && !partial.arrow().shot->creative_only &&
                partial.arrow().shot->has_origin && !partial.arrow().shot->launched && partial.arrow().shot->weapon == bow &&
                partial.velocity.z > .31 && partial.velocity.z < .33 && partial.position.x == feet.x &&
                partial.position.z == feet.z && partial.position.y == feet.y + static_cast<double>(1.62f) - 0.1f,
                "the shortest useful pull starts at the eye with a small forward component");
        const auto sound = of_kind(w.server->events(), TraceKind::arrow_shot_sound);
        require(sound.size() == 1 && sound[0].a == 1 && sound[0].b == ((68ull << 32) | 28) &&
                sound[0].c >> 32 == 8 && of_kind(w.server->events(), TraceKind::player_bow_broken).empty(),
                "a single sound originates at the shooter, not the projectile");
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound[0].c));
        require(pitch >= 0.67f && pitch <= 0.89f, "short pull pitch");
        require(slot(hand) == ItemStack{items::bow, 1, 1} && slot(other) == ItemStack{items::arrow, 1} && slot(9) == arrows,
                "ready hand before the backpack");
        w.recover();
        w.step({PlayerMode{who, 2, true}, PlayerSneak{who}, release(20)});
        const auto full = w.server->appearance(ow, {2}).value();
        require(full.arrow().shot && full.arrow().shot->critical && !full.arrow().shot->creative_only &&
                full.velocity.z > 2.94 && full.velocity.z < 3.06 && std::abs(full.position.y - 2.17) < 1e-6 &&
                slot(hand).damage == 2 && slot(other).empty() && slot(9) == arrows, "adventure uses the crouched eye and last arrow");
        const auto arrow_header = storage::encode_checkpoint(w.saved);
        const auto& avatar = w.saved.state.players.front().avatar.value();
        require(avatar.on_ground == grounded && (avatar.vertical_motion < 0) == !grounded,
                "only an unreported landing retains vertical motion");
        require(std::ranges::contains(format_markers(arrow_header), 138) == !grounded,
                "vertical inertia extends the motion record");
        require(markers_beside_avatars(arrow_header) == std::vector{130, 113, 90, 88} &&
                full.arrow().shot->weapon == ItemStack{items::bow, 1, 1},
                "launch history, inhabited time, arrow and adventure player");
        w.step({SetPlayerSlot{who, hand, {items::bow, 1, 383}}, release(65535), release(20)});
        const auto broken = of_kind(w.server->events(), TraceKind::player_bow_broken);
        require(broken.size() == 1 && broken[0].a == who.hi && broken[0].b == who.lo && broken[0].c == hand &&
                of_kind(w.server->events(), TraceKind::arrow_shot_sound).size() == 1,
                "only the hand holding the broken bow reports a break and only one shot sounds");
        require(w.saved.state.next_entity_id == 4 && slot(hand).empty() && slot(9) == ItemStack{items::arrow, 1} &&
                w.server->appearance(ow, {3})->velocity == full.velocity &&
                w.server->appearance(ow, {3})->arrow().shot->weapon == ItemStack{items::bow, 1, 383},
                "long draw saturates, a broken bow cannot release another arrow");
        w.recover();
    };
    for (auto id : {"java-1.21.4", "java-1.21.8"})
        for (std::uint8_t hand : {36, 45}) {
            check(id, hand, false);
            check(id, hand, true);
        }
}

CIRCUIT_TEST("a bow release rechecks the current mode, ammunition, slot and selected hand") {
    constexpr Vec3 feet{7.5, 1, 3.5};
    const ItemStack bow{items::bow, 1}, arrows{items::arrow, 12};
    const PlayerBow use{who, 36, 20, -90, 0, 9190};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(id, {}, portal_rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, bow}, use,
                SetPlayerSlot{who, 9, arrows}, PlayerResume{who, 1}, use, PlayerResume{who, 0},
                SetPlayerSlot{who, 45, {items::tipped_arrow, 1}}, use,
                SetPlayerSlot{who, 45, {}}, SetPlayerSlot{who, 36, {items::stick, 1}}, use});
        require(of_kind(w.server->events(), TraceKind::command_rejected).size() == 4 && w.saved.state.next_entity_id == 1 &&
                w.server->player(who)->slots[9] == arrows, "no effect for four stale uses");
        w.step({SetPlayerSlot{who, 36, bow}, SetPlayerSlot{who, 9, {}}, PlayerMode{who, 1}, use});
        const auto shot = w.server->appearance(ow, {1}).value();
        require(shot.velocity.x > 2.94 && std::abs(shot.velocity.z) < .06 && shot.arrow().shot->creative_only &&
                w.server->player(who)->slots[36] == bow, "creative fires without arrows and wear");
        w.step({PlayerMode{who, 3}, use, PlayerMode{who, 1}, PlayerPresence{who, feet, false, false}, use});
        require(of_kind(w.server->events(), TraceKind::command_rejected).size() == 2 && w.saved.state.next_entity_id == 2,
                "spectator and absent players are rejected");
        w.recover();
    }
}

CIRCUIT_TEST("an enchanted bow needs an arrow for infinity and records only launch effects on the projectile") {
    const PlayerBow use{who, 45, 10, 0, -30, 781};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        auto data = std::make_shared<GameData>();
        data->bow = {21, 17, 35, 36};
        data->enchantments_of = [](const ComponentPatch&, bool stored) {
            require(!stored, "worn bow does not use a book");
            return std::vector<std::pair<std::uint32_t, std::int32_t>>{{21, 1}, {35, 3}, {36, 2}, {17, 1}};
        };
        Actions w(id, data, portal_rules);
        constexpr std::uint16_t type = 10;
        std::vector<std::byte> raw{std::byte{4}, std::byte{17}, std::byte{1}, std::byte{21}, std::byte{1},
                                   std::byte{35}, std::byte{3}, std::byte{36}, std::byte{2}};
        if (w.bundle.protocol == 769) raw.push_back(std::byte{1});
        const ItemStack bow{items::bow, 1, 0, ComponentPatch::make(w.bundle.protocol, {{type, raw}}, {}, {})};
        const ItemStack one{items::arrow, 1};
        w.step({PlayerPresence{who, {7.5, 1, 3.5}}, PlayerMode{who, 0}, SetPlayerSlot{who, 45, bow}, use});
        require(w.saved.state.next_entity_id == 1, "infinity needs ammunition");
        w.step({SetPlayerSlot{who, 36, one}, use});
        const auto e = w.server->appearance(ow, {1}).value();
        require(e.arrow().shot && e.arrow().shot->creative_only && e.arrow().shot->power == 3 && e.arrow().shot->punch == 2 &&
                !e.arrow().shot->critical && e.arrow().fire > 0 && e.velocity.y > .59 && e.velocity.y < .66 &&
                w.server->player(who)->slots[36] == one && w.server->player(who)->slots[45].damage == 1,
                "infinity preserves the arrow while the other effects accompany the projectile");
        w.recover();
    }
}

CIRCUIT_TEST("a player arrow can only be picked up once after impact with space and the right game mode") {
    constexpr Vec3 feet{8.5, 1, 8.5};
    constexpr PlayerBow down{who, 36, 20, 0, 90, 9493};
    const ItemStack bow{items::bow, 1}, one{items::arrow, 1};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool creative : {false, true}) {
        Actions w(version, {}, portal_rules);
        const PickUp take{who, {1}, 36, creative};
        const auto shot = [&] { return w.server->entity(ow, {1}); };
        const auto slot = [&](std::uint8_t i) { return w.server->player(who)->slots[i]; };
        w.step({PlayerPresence{who, feet}, PlayerMode{who, static_cast<std::uint8_t>(creative)},
                SetPlayerSlot{who, 36, bow}, SetPlayerSlot{who, 37, one}, down, take});
        require(shot() && slot(37) == (creative ? one : ItemStack{}) &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1, "no pickup before impact");
        // The command phase precedes entity movement. Let the impact
        // and the whole recovery delay elapse with no further requests.
        for (int step = 0; step < 8; ++step) w.step();
        require(shot() && shot()->arrow().in_ground && shot()->arrow().shot && !shot()->arrow().shot->shake,
                "settled shot above the floor");
        w.step({PickUp{who, {1}, 37, creative}, PickUp{who, {1}, 36, !creative}, PlayerMode{who, 3}, take});
        require(shot() && of_kind(w.server->events(), TraceKind::command_rejected).size() == 3,
                "wrong hand, stale authority and spectator cannot remove the arrow");
        if (!creative) {
            std::vector<CommandBody> commands{PlayerMode{who, 2, true}};
            for (std::uint8_t i = 9; i < 45; ++i)
                if (i != 36) commands.emplace_back(SetPlayerSlot{who, i, {items::stick, 64}});
            commands.emplace_back(take);
            w.step(std::move(commands));
            require(shot() && of_kind(w.server->events(), TraceKind::command_rejected).size() == 1,
                    "a full inventory leaves the arrow available");
            w.step({SetPlayerSlot{who, 37, {}}, take, take});
        } else {
            w.step({PlayerMode{who, 0}, PickUp{who, {1}, 36, false}});
            require(shot() && of_kind(w.server->events(), TraceKind::command_rejected).size() == 1,
                    "a later mode change does not make a free arrow collectible");
            w.step({PlayerMode{who, 1}, take, take});
        }
        require(!shot() && slot(37) == one &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1 &&
                of_kind(w.server->events(), TraceKind::entity_removed).size() == 1,
                "give a normal arrow once or clear creative ammunition without an extra item");
        w.recover();
    }
}

CIRCUIT_TEST("shield readiness checks the hand, living presence and equipment at the admitting command") {
    const ItemStack shield{items::shield, 1};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(version, {}, portal_rules);
        const PlayerShield main{who, 36}, off{who, 45};
        w.step({main, PlayerPresence{who, {8.5, 1, 8.5}}, PlayerMode{who, 0}, main,
                SetPlayerSlot{who, 36, shield}, main, PlayerResume{who, 1}, main,
                SetPlayerSlot{who, 45, shield}, off, PlayerMode{who, 3}, off});
        const auto rejected = of_kind(w.server->events(), TraceKind::command_rejected);
        require(rejected.size() == 4 && w.server->player(who)->slots[36] == shield &&
                w.server->player(who)->slots[45] == shield, "only a held shield on an active body can guard");
        w.recover();
    }
}

CIRCUIT_TEST("an arrow chooses the first active body and publishes its owner, impact and impulse in order") {
    constexpr PlayerKey near{340, 19}, behind{301, 402};
    constexpr Vec3 from{7.5, 1, 2.5}, to{7.5, 1, 6.5};
    const PlayerBow release{who, 36, 20, 0, 0, 4198};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t mode : {0, 1, 2, 3}) {
        Actions w(version, {}, portal_rules);
        w.step({PlayerPresence{who, from}, PlayerPresence{behind, {7.5, 1, 7.5}}, PlayerPresence{near, to},
                PlayerMode{who, 0}, PlayerMode{behind, 0}, PlayerMode{near, mode, mode == 2},
                PlayerMove{near, to, -180, 0, true}, SetPlayerSlot{who, 36, {items::bow, 1}},
                SetPlayerSlot{who, 45, {items::arrow, 1}}, release});
        const auto active = [&] { return w.server->entity(ow, {1}); };
        const auto hp = [&](PlayerKey key) { return w.server->player(key)->avatar->living.health; };
        require(active() && active()->arrow().shot->left_owner && hp(who) == 20 && hp(near) == 20 &&
                active()->position.z > 5.4, "the first movement leaves the owner without a hit");
        w.step();
        const auto events = w.server->events();
        if (mode == 1) {
            require(active() && active()->velocity.z < 0 && hp(near) == 20 && hp(behind) == 20 &&
                    of_kind(events, TraceKind::player_hurt).empty() && of_kind(events, TraceKind::arrow_hit_sound).empty(),
                    "creative is an invulnerable contact, not a spectator");
        } else {
            const auto target = mode == 3 ? behind : near;
            require(!active() && hp(target) >= 10 && hp(target) <= 14 && hp(mode == 3 ? near : behind) == 20 &&
                    hp(who) == 20, "only the nearest targetable body takes the critical hit");
            const auto source = std::ranges::find(events, TraceKind::player_arrow_source, &TraceRecord::kind);
            require(source != events.end() && events.end() - source >= 5 &&
                    source->a == who.hi && source->b == who.lo && source->c == 1 &&
                    source[1].kind == TraceKind::player_hurt && source[1].a == target.hi && source[1].b == target.lo &&
                    (source[1].c & 255) == static_cast<unsigned>(Harm::arrow) && (source[1].c & hurt_event::fresh) &&
                    (source[1].c & hurt_event::impulse) && source[2].kind == TraceKind::player_impulse &&
                    source[3].kind == TraceKind::arrow_hit_sound && source[3].a == 1 &&
                    source[4].kind == TraceKind::entity_removed, "cause and direct projectile survive removal");
            if (mode != 3) {
                const auto yaw = std::bit_cast<float>(static_cast<std::uint32_t>(source[1].c >> 32));
                require(yaw > 88 && yaw < 92 && static_cast<int>(bits_double(source[2].b) * 8000) == 2201 &&
                        static_cast<int>(bits_double(source[2].c) * 8000) == 1747, "grounded client impulse and hurt direction");
            }
        }
        w.recover();
    }
}

CIRCUIT_TEST("an arrow rechecks an active shield on contact and cannot use the previous tick or a stale hand") {
    constexpr PlayerKey target{1005, 318};
    constexpr Vec3 from{7.5, 1, 2.5}, to{7.5, 1, 6.5};
    const PlayerBow release{who, 36, 20, 0, 0, 4198};
    enum class Guard { ready, released, switched, back };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const auto action : {Guard::ready, Guard::released, Guard::switched, Guard::back}) {
        Actions w(version, {}, portal_rules);
        const PlayerShield guard{target, 45};
        w.step({PlayerPresence{who, from}, PlayerPresence{target, to}, PlayerMode{who, 0}, PlayerMode{target, 0},
                PlayerMove{target, to, action == Guard::back ? 0.f : -180.f, 0, true},
                SetPlayerSlot{target, 45, {items::shield, 1}}, guard,
                SetPlayerSlot{who, 36, {items::bow, 1}}, SetPlayerSlot{who, 45, {items::arrow, 1}}, release});
        std::vector<CommandBody> commands;
        if (action != Guard::released) commands.emplace_back(guard);
        if (action == Guard::switched) commands.emplace_back(SetPlayerSlot{target, 45, {items::stick, 1}});
        w.step(std::move(commands));
        const auto hits = of_kind(w.server->events(), TraceKind::player_hurt);
        const auto live = w.server->entity(ow, {1});
        const auto inv = w.server->player(target);
        const bool blocked = action == Guard::ready;
        require(hits.size() == 1 && bool(hits.front().c & hurt_event::blocked) == blocked &&
                bool(hits.front().c & hurt_event::fresh) != blocked, "only the raised, equipped and facing shield blocks");
        if (blocked) {
            require(live && live->velocity.z < 0 && inv->avatar->living.health == 20 && inv->slots[45].damage >= 7 &&
                    of_kind(w.server->events(), TraceKind::arrow_hit_sound).empty(), "a shield deflects the shot and wears");
        } else {
            require(!live && inv->avatar->living.health < 20 && inv->slots[45].damage == 0, "a real hit consumes the shot");
        }
        w.recover();
    }
}

std::shared_ptr<GameData> arrow_game() {
    auto data = std::make_shared<GameData>();
    data->bow.infinity = 21;
    data->enchantments_of = [](const ComponentPatch&, bool) {
        return std::vector<std::pair<std::uint32_t, std::int32_t>>{{21, 1}};
    };
    data->arrow_effects_of = [](const ItemStack& item) -> std::optional<GameData::ArrowEffects> {
        if (item.damage || item.empty()) return {};
        if (item.item == items::spectral_arrow) return GameData::ArrowEffects{{{23, {0, 200}}}};
        if (item.components.empty()) return {};
        if (item.item == items::arrow) return GameData::ArrowEffects{};
        if (item.item != items::tipped_arrow) return {};
        const int duration = item.components.protocol() == 769 ? 96 : 12;
        return GameData::ArrowEffects{{{0, {2, duration, true, false, false}}}};
    };
    return data;
}

ComponentPatch marked_arrow(int protocol) {
    return ComponentPatch::make(protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
}

CIRCUIT_TEST("special arrow selection with infinity preserves the projectile through recovery and returns the same stack once") {
    constexpr PlayerBow down{who, 36, 20, 0, 90, 9493};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool creative : {false, true})
        for (const auto item : {items::spectral_arrow, items::tipped_arrow, items::arrow}) {
            auto data = arrow_game();
            Actions w(version, data, portal_rules);
            std::vector<std::byte> raw{std::byte{1}, std::byte{21}, std::byte{1}};
            if (w.bundle.protocol == 769) raw.push_back(std::byte{1});
            const ItemStack bow{items::bow, 1, 0, ComponentPatch::make(w.bundle.protocol, {{10, raw}}, {}, {})};
            const auto tag = marked_arrow(w.bundle.protocol);
            const ItemStack special{item, 2, 0, tag}, unit{item, 1, 0, tag}, plain{items::arrow, 5};
            const bool free = creative || item == items::arrow;
            const auto shot = [&] { return w.server->entity(ow, {1}); };
            const auto slot = [&](std::uint8_t i) { return w.server->player(who)->slots[i]; };
            w.step({PlayerPresence{who, {8.5, 1, 8.5}}, PlayerMode{who, static_cast<std::uint8_t>(creative)},
                    SetPlayerSlot{who, 36, bow}, SetPlayerSlot{who, 37, plain}, SetPlayerSlot{who, 45, special}, down});
            require(shot() && shot()->arrow().shot && shot()->arrow().shot->projectile == unit &&
                    shot()->arrow().shot->creative_only == free && slot(37) == plain && slot(45) == (free ? special : unit),
                    "offhand priority, one projectile and the correct cost");
            w.recover();
            for (int tick = 0; tick < 8; ++tick) w.step();
            require(shot() && shot()->arrow().in_ground && shot()->arrow().shot->projectile == unit,
                    "carried projectile survives impact and recovery");
            const PickUp take{who, {1}, 36, creative};
            if (free && !creative) {
                w.step({take});
                require(shot() && slot(45) == special && slot(37) == plain, "a free arrow cannot be farmed");
            } else {
                w.step({take, take});
                const auto inv = w.server->player(who);
                int total{};
                for (const auto& stack : inv->slots)
                    if (stack.item == item && stack.components == tag) total += stack.count;
                require(!shot() && total == 2 && slot(37) == plain &&
                        of_kind(w.server->events(), TraceKind::entity_removed).size() == 1,
                        "single exact pickup or creative removal");
            }
            w.recover();
        }
}

CIRCUIT_TEST("a special arrow applies its own versioned effect only on an accepted player hit") {
    constexpr PlayerKey target{340, 19};
    constexpr PlayerBow release{who, 36, 20, 0, 0, 4198};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (const bool guard : {false, true})
        for (const auto item : {items::spectral_arrow, items::tipped_arrow}) {
            Actions w(version, arrow_game(), portal_rules);
            const bool spectral = item == items::spectral_arrow;
            const ItemStack arrow{item, 1, 0, spectral ? ComponentPatch{} : marked_arrow(w.bundle.protocol)};
            const Vec3 to{7.5, 1, 6.5};
            const PlayerShield block{target, 45};
            w.step({PlayerPresence{who, {7.5, 1, 2.5}}, PlayerPresence{target, to}, PlayerMode{who, 0}, PlayerMode{target, 0},
                    PlayerMove{target, to, -180.f, 0, true}, SetPlayerSlot{target, 45, {items::shield, 1}},
                    SetPlayerSlot{who, 36, {items::bow, 1}}, SetPlayerSlot{who, 45, arrow}, release});
            require(w.server->entity(ow, {1}) && w.server->entity(ow, {1})->arrow().shot->projectile == arrow &&
                    w.server->player(who)->slots[45].empty(), "consume the last arrow and carry it in flight");
            if (guard) w.step({block});
            else w.step();
            const auto victim = w.server->player(target);
            const auto& life = victim->avatar->living;
            require(w.server->player(who)->avatar->living.effects.empty(), "no effect on owner");
            if (guard) {
                require(life.health == 20 && life.effects.empty() && w.server->entity(ow, {1}), "no potion through shield");
            } else {
                const auto duration = w.bundle.protocol == 769 ? 96 : 12;
                const auto expected = spectral ? effects::Level{0, 200} : effects::Level{2, duration, true, false, false};
                require(life.health < 20 && life.effects.size() == 1 && life.effects.front().id == (spectral ? 23 : 0) &&
                        life.effects.front().levels.front() == expected, "correct flags, duration and amplifier on impact");
                w.step();
                const auto next = w.server->player(target);
                require(next->avatar->living.effects.front().levels.front().duration == expected.duration - 1,
                        "the player's living clock ages the effect");
            }
            w.recover();
        }
}

CIRCUIT_TEST("an unrecognized special arrow cannot spend a fallback arrow or advance the shot") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto data = arrow_game();
        Actions w(version, data, portal_rules);
        const ItemStack bow{items::bow, 1}, plain{items::arrow, 1}, bad{items::tipped_arrow, 1};
        w.step({PlayerPresence{who, {8.5, 1, 8.5}}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, bow},
                SetPlayerSlot{who, 37, plain}, SetPlayerSlot{who, 45, bad}, PlayerBow{who, 36, 20, 0, 0, 4198}});
        const auto inv = w.server->player(who);
        require(!can_draw_bow(*inv, 36, false, data.get()) && inv->slots[36] == bow && inv->slots[37] == plain &&
                inv->slots[45] == bad && w.saved.state.next_entity_id == 1 &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1,
                "no silent downgrade, wear or allocation");
        w.recover();
    }
}

CIRCUIT_TEST("an intangible arrow costs one item without permitting a survival pickup") {
    constexpr PlayerBow down{who, 36, 20, 0, 90, 9493};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto data = arrow_game();
        data->arrow_effects_of = [](const ItemStack&) -> std::optional<GameData::ArrowEffects> {
            return GameData::ArrowEffects{{}, {}, true};
        };
        Actions w(version, data, portal_rules);
        const auto tag = marked_arrow(w.bundle.protocol);
        const ItemStack two{items::arrow, 2, 0, tag}, one{items::arrow, 1, 0, tag};
        w.step({PlayerPresence{who, {8.5, 1, 8.5}}, PlayerMode{who, 0},
                SetPlayerSlot{who, 36, {items::bow, 1}}, SetPlayerSlot{who, 37, two}, down});
        const auto shot = [&] { return w.server->entity(ow, {1}); };
        require(shot() && shot()->arrow().shot && shot()->arrow().shot->creative_only &&
                shot()->arrow().shot->projectile == one && w.server->player(who)->slots[37] == one,
                "consumption is independent of pickup rights");
        for (int tick = 0; tick < 8; ++tick) w.step();
        w.step({PickUp{who, {1}, 36, false}});
        require(shot() && w.server->player(who)->slots[37] == one, "survival cannot retrieve a marked arrow");
        w.step({PlayerMode{who, 1}, PickUp{who, {1}, 36, true}});
        require(!shot() && w.server->player(who)->slots[37] == one, "creative clears the arrow with no extra item");
        w.recover();
    }
}

std::vector<AnimalStrike> animal_results(const Actions& w) {
    const auto& events = w.server->events();
    std::vector<AnimalStrike> result;
    for (std::size_t i = 0; i < events.size(); ++i) {
        if (events[i].kind != TraceKind::animal_strike) continue;
        require(i && i + 1 < events.size() && events[i-1].kind == TraceKind::player_attack &&
                events[i-1].a == who.hi && events[i-1].b == who.lo && events[i-1].c != 0,
                "a bound attack immediately precedes each result");
        result.push_back(animal_strike_data(events[i], events[i+1]).value());
        const bool moved = i + 2 < events.size() && events[i+2].kind == TraceKind::animal_strike_motion;
        require(moved == bool(result.back().flags & strike::hit), "only applied strikes publish their motion");
        if (moved) {
            auto next = events[i+1].key;
            ++next.seq;
            require(events[i+2].key == next && events[i+2].pos == events[i].pos &&
                    events[i+2].dimension == events[i].dimension, "motion stays in the hit root");
        }
    }
    return result;
}

void pearl_target(Actions& w, ItemStack held = {}, bool loot = true) {
    constexpr Vec3 origin{8.5, 1, 3.5};
    w.step({SetDifficulty{2}, SetGameRule{"doMobLoot", loot ? 1 : 0}, PlayerPresence{who, origin},
            PlayerMode{who, 1}, SetPlayerSlot{who, 36, {items::ender_pearl, 1}}, place({8, 2, 8}, blocks::stone())});
    w.step({PlayerPearl{who, 36, 0, 0, 34}});
    w.step({SetPlayerSlot{who, 36, held}});
    for (int i = 0; i < 4 && w.server->entity(ow, {1}); ++i) w.step();
    const auto e = w.server->entity(ow, {2}).value();
    require(e.kind == EntityKind::endermite && e.position == origin && e.endermite().health == 8, "live pearl target");
}

std::vector<AnimalStrike> endermite_results(const Actions& w) {
    const auto& events = w.server->events();
    std::vector<AnimalStrike> result;
    for (std::size_t i = 0; i < events.size(); ++i) {
        if (events[i].kind != TraceKind::endermite_hurt) continue;
        require(i && i + 1 < events.size() && events[i - 1].kind == TraceKind::player_attack &&
                events[i - 1].a == who.hi && events[i - 1].b == who.lo && events[i - 1].c != 0,
                "the command and its result stay adjacent");
        result.push_back(endermite_strike_data(events[i], events[i + 1]).value());
        const bool moves = i + 2 < events.size() && events[i + 2].kind == TraceKind::animal_strike_motion;
        require(moves == bool(result.back().flags & strike::hit), "one motion per applied hit");
    }
    return result;
}

CIRCUIT_TEST("an endermite protects the actual melee amount through journal recovery and a stronger blow") {
    constexpr PlayerAttackAnimal weak{who, {2}, 0}, full{who, {2}, 30};
    constexpr Vec3 from{8.5, 1, 1.5};
    const ItemStack sword{items::by_name("minecraft:iron_sword").value(), 1};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool armed : {false, true}) {
        Actions w(game, {}, portal_rules);
        pearl_target(w, armed ? sword : ItemStack{});
        w.step({PlayerPresence{who, from}, PlayerMode{who, 0}, weak, weak});
        const auto hits = endermite_results(w);
        const auto expected = armed ? 6.f : 1.f;
        const auto first = w.server->entity(ow, {2}).value();
        const auto motion = of_kind(w.server->events(), TraceKind::animal_strike_motion);
        require(hits.size() == 2 && hits[0].target == first.id && hits[0].before == 8 &&
                hits[0].after < 8 && hits[0].after > 8 - expected && hits[1].after == hits[0].after &&
                (hits[0].flags & strike::fresh) && !(hits[1].flags & strike::hit) &&
                first.endermite().hurt_time == 9 && first.endermite().activity.last_hit > 0 &&
                motion.size() == 1 && bits_double(motion[0].c) == .4f &&
                w.server->player(who)->slots[36].damage == (armed ? 1 : 0), "one impulse and one wear");
        w.recover();
        w.step({full});
        const auto again = endermite_results(w).at(0);
        const auto body = w.server->entity(ow, {2}).value();
        require(!(again.flags & strike::fresh) && (again.flags & strike::hit) && again.before == hits[0].after &&
                again.after == again.before - (expected - first.endermite().activity.last_hit) &&
                body.endermite().hurt_time == 8 && body.endermite().activity.last_hit == expected,
                "the stronger amount takes effect without restarting the clock");
        w.recover();
    }
}

CIRCUIT_TEST("a fatal endermite strike gives one three-point orb and a single delayed removal") {
    constexpr PlayerAttackAnimal hit{who, {2}, 30};
    constexpr Vec3 from{8.5, 1, 1.5};
    const ItemStack axe{items::by_name("minecraft:iron_axe").value(), 1};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool loot : {false, true}) {
        Actions w(game, {}, portal_rules);
        pearl_target(w, axe, loot);
        w.step({PlayerPresence{who, from}, PlayerMode{who, 0}, hit, hit});
        const auto first = endermite_results(w);
        const auto e = w.server->entity(ow, {2}).value();
        const auto orb = w.server->appearance(ow, {3});
        require(first.size() == 1 && (first[0].flags & strike::killed) && first[0].after == 0 &&
                e.endermite().death_time == 1 && of_kind(w.server->events(), TraceKind::command_rejected).size() == 1,
                "a corpse cannot be struck a second time");
        require(bool(orb) == loot && (!orb || (orb->kind == EntityKind::experience_orb &&
                orb->position == first[0].feet && orb->orb().experience == 3 && orb->orb().orbs == 1)),
                "experience is awarded at the exact feet when enabled");
        w.recover();
        for (int i = 2; i <= 19; ++i) w.step();
        require(w.server->entity(ow, {2})->endermite().death_time == 19, "last death turn");
        w.recover();
        w.step();
        const auto gone = of_kind(w.server->events(), TraceKind::entity_removed);
        require(!w.server->entity(ow, {2}) && std::ranges::count_if(gone, [](const auto& r) {
            return r.a == 2 && r.b == static_cast<unsigned>(RemovalReason::hurt) &&
                   r.c == static_cast<unsigned>(EntityKind::endermite);
        }) == 1, "only the twentieth turn retires the body");
        w.recover();
    }
}

CIRCUIT_TEST("animal melee retains the target, hit window and exact contact point through recovery") {
    constexpr Vec3 feet{8.5, 1, 4.5}, target{8.5, 1, 6.5};
    constexpr PlayerAttackAnimal punch{who, {1}, 30};
    for (auto version : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {AnimalSpecies::cow, AnimalSpecies::sheep, AnimalSpecies::chicken, AnimalSpecies::pig}) {
            Actions w(version, {}, portal_rules);
            SpawnAnimal spawn{kind, target, 0, 600};
            if (kind == AnimalSpecies::chicken) spawn.egg_lay_time = 3000;
            w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, spawn});
            const auto old = w.server->entity(ow, {1}).value();
            const auto limit = AnimalInjury::maximum(old.kind);
            w.step({punch, punch});
            const auto hits = animal_results(w);
            const auto body = w.server->entity(ow, {1}).value();
            require(hits.size() == 2 && hits[0].target == old.id && hits[0].species == kind && !hits[0].baby &&
                    hits[0].feet == target && hits[0].before == limit && hits[0].after == limit - 1 &&
                    (hits[0].flags & strike::fresh) && !(hits[1].flags & strike::hit) &&
                    hits[1].before == hits[0].after && hits[1].after == hits[0].after && hits[1].feet == target,
                    "the next input uses this command's damage without advancing time");
            require(body.animal().injury.damage == 1 && body.animal().injury.hurt_time == 9 &&
                    !body.animal().timers.in_love && body.uuid == old.uuid && body.position == target &&
                    body.velocity.z == 0.4f * (w.bundle.protocol == 769 ? 0.98 : 1.),
                    "one impulse and one normal animal turn");
            w.recover();
            w.step({punch});
            require(!(animal_results(w).at(0).flags & strike::hit), "restored invulnerability");
            for (int i = 0; i < 8; ++i) w.step();
            w.step({punch});
            require((animal_results(w).at(0).flags & strike::fresh) && w.server->entity(ow, {1})->animal().injury.damage == 2,
                    "a later unprotected strike takes effect");
            w.recover();
        }
}

CIRCUIT_TEST("animal melee refuses invalid contacts without wearing the selected item") {
    constexpr Vec3 feet{8.5, 1, 4.5};
    constexpr PlayerAttackAnimal attack{who, {1}, 30};
    const ItemStack sword{items::by_name("minecraft:diamond_sword").value(), 1};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(version, {}, portal_rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, sword},
                SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 6.5}}, SpawnAnimal{AnimalSpecies::sheep, {8.5, 1, 12.5}}});
        w.step({PlayerAttackAnimal{who, {2}, 0}, PlayerAttackAnimal{who, {2}, 30},
                PlayerAttackAnimal{who, {3}, 30}, PlayerAttackAnimal{{42, 15}, {1}, 30}});
        require(of_kind(w.server->events(), TraceKind::command_rejected).size() == 4 && animal_results(w).empty() &&
                w.server->player(who)->slots[36] == sword && !w.server->entity(ow, {1})->animal().injury.active(),
                "out of reach at either charge, stale and absent");
        w.step({PlayerMode{who, 3}, attack});
        require(of_kind(w.server->events(), TraceKind::command_rejected).size() == 1 && animal_results(w).empty() &&
                w.server->player(who)->slots[36] == sword, "no spectator damage");
        w.step({PlayerMode{who, 0}, attack});
        require(animal_results(w).size() == 1 && w.server->player(who)->slots[36].damage == 1 &&
                w.server->entity(ow, {1})->animal().injury.damage == 7, "survival resolves at command time");
        w.recover();
    }
}

CIRCUIT_TEST("animal melee charges one sword per sweep and reports only nearby secondary targets") {
    constexpr Vec3 feet{8.5, 1, 4.5};
    const ItemStack sword{items::by_name("minecraft:iron_sword").value(), 1};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(version, {}, portal_rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, sword},
                SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 6.5}}, SpawnAnimal{AnimalSpecies::sheep, {9.7, 1, 6.5}},
                SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 7.5}}});
        w.step({PlayerMove{who, feet, 0, 0, true}, PlayerAttackAnimal{who, {1}, 30}});
        const auto hits = animal_results(w);
        require(hits.size() == 2 && (hits[0].flags & strike::sweep) && (hits[1].flags & strike::secondary) &&
                hits[0].target.value == 1 && hits[0].before - hits[0].after == 6 &&
                hits[1].target.value == 2 && hits[1].before - hits[1].after == 1 &&
                !w.server->entity(ow, {3})->animal().injury.active() && w.server->player(who)->slots[36].damage == 1,
                "the three-block boundary excludes the last animal");
        const auto motions = of_kind(w.server->events(), TraceKind::animal_strike_motion);
        const auto older = w.bundle.protocol == 769;
        require(motions.size() == 2 && std::abs(bits_double(motions[1].a) -
                    (older ? .20579830523764417 : .10289915261882208)) < 1e-14 &&
                std::abs(bits_double(motions[1].c) -
                    (older ? .5429971783763061 : .5714985936585014)) < 1e-14, "version-specific order of pushes");
        w.recover();
    }
}

CIRCUIT_TEST("animal melee preserves a lethal blow, broken tool, rewards and the dying interval across a restart") {
    constexpr PlayerAttackAnimal attack{who, {1}, 30};
    ItemStack axe{items::by_name("minecraft:iron_axe").value(), 1};
    axe.damage = static_cast<std::uint16_t>(items::max_damage(axe) - 1);
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (int case_id : {0, 1, 2}) {
        Actions w(version, {}, portal_rules);
        w.step({PlayerPresence{who, {8.5, 1, 4.5}}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, axe},
                SetGameRule{"doMobLoot", case_id == 2 ? 0 : 1},
                SpawnAnimal{AnimalSpecies::sheep, {8.5, 1, 6.5}, case_id == 1 ? -300 : 0}});
        w.step({attack, attack});
        const auto hits = animal_results(w);
        require(hits.size() == 1 && hits[0].after == 0 && (hits[0].flags & strike::killed) &&
                hits[0].baby == (case_id == 1) && w.server->player(who)->slots[36].empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1 &&
                w.server->entity(ow, {1})->animal().injury.death_time == 1,
                "one command, a single lethal hit, then one dying turn");
        int drops = 0, xp = 0;
        for (const auto& entity : w.saved.state.level(ow).entities) {
            if (entity.kind == EntityKind::item) ++drops;
            if (entity.kind == EntityKind::experience_orb) xp += entity.orb().experience * entity.orb().orbs;
        }
        require(case_id == 0 ? drops == 2 && xp >= 1 && xp <= 3 : !drops && !xp, "adult rewards and negative controls");
        w.recover();
        for (int i = 1; i < 19; ++i) w.step();
        require(w.server->entity(ow, {1})->animal().injury.death_time == 19, "last visible dying turn");
        w.step();
        require(!w.server->entity(ow, {1}), "removed on turn twenty");
        w.recover();
    }
}

CIRCUIT_TEST("animal melee stronger hits count only the increase in the current window") {
    constexpr Vec3 feet{8.5, 1, 4.5}, target{8.5, 1, 6.5};
    constexpr PlayerAttackAnimal attack{who, {1}, 30};
    const ItemStack sword{items::by_name("minecraft:iron_sword").value(), 1};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool controlled : {false, true}) {
        Actions w(version, {}, portal_rules);
        SpawnAnimal spawn{AnimalSpecies::cow, target};
        spawn.controlled_cow = controlled;
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, spawn});
        w.step({attack, attack, SetPlayerSlot{who, 36, sword}, attack});
        const auto hits = animal_results(w);
        require(hits.size() == 3 && hits[0].before == 10 && hits[0].after == 9 &&
                hits[1].before == 9 && hits[1].after == 9 && hits[2].before == 9 && hits[2].after == 4 &&
                (hits[2].flags & strike::hit) && !(hits[2].flags & strike::fresh) &&
                w.server->player(who)->slots[36].damage == 1, "the same victim sees cumulative loss six");
        const auto body = w.server->entity(ow, {1}).value();
        const auto speeds = of_kind(w.server->events(), TraceKind::animal_strike_motion);
        require(speeds.size() == 2 && speeds[0].c == double_bits(0.4f) && speeds[1].c == speeds[0].c &&
                body.animal().injury.hurt_time == 9, "neither a second push nor extra aging");
        require(body.position.z == target.z + (controlled ? 0.4f : 0) &&
                body.velocity.z == double(0.4f) * (controlled ? double(0.91f) : (w.bundle.protocol == 769 ? .98 : 1.)),
                "initial knockback precedes movement, including when AI is disabled");
        w.recover();
    }
}

CIRCUIT_TEST("weak melee preserves the measured health bits and the protected hit through a cold restart") {
    constexpr Vec3 feet{8.5, 1, 4.5}, target{8.5, 1, 6.5};
    constexpr PlayerAttackAnimal weak{who, {1}, 0}, strong{who, {1}, 30};
    const ItemStack sword{items::by_name("minecraft:iron_sword").value(), 1};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool armed : {false, true}) {
        Actions w(version, {}, portal_rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SpawnAnimal{AnimalSpecies::cow, target}});
        if (armed) w.step({SetPlayerSlot{who, 36, sword}});
        w.step({weak, weak});
        const auto hits = animal_results(w);
        // The two observed metadata health fields are 411cac08 and 410cad58.
        const float hp = std::bit_cast<float>(armed ? 0x410cad58U : 0x411cac08U);
        const auto body = w.server->entity(ow, {1}).value();
        require(hits.size() == 2 && hits[0].before == 10 && hits[0].after == hp && hits[1].before == hp &&
                hits[1].after == hp && !(hits[1].flags & strike::hit) &&
                body.animal_health() == hp && body.animal_fractions().previous > 0 &&
                w.server->player(who)->slots[36].damage == (armed ? 1 : 0), "no extra damage or wear");
        w.recover();
        w.step({strong});
        const auto next = animal_results(w).at(0);
        const auto current = w.server->entity(ow, {1}).value();
        const auto full = armed ? 6.f : 1.f;
        require(next.before == hp && next.after == hp - (full - body.animal_last_hit()) &&
                !(next.flags & strike::fresh) && current.animal_last_hit() == full &&
                current.animal_health() == next.after && current.animal().injury.hurt_time == 8,
                "the stronger blow deducts the exact protected amount");
        w.recover();
    }
}

CIRCUIT_TEST("animal melee measures the current pose against the actual species box") {
    constexpr Vec3 feet{8.5, 1, 4.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(version, {}, portal_rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 10.945}},
                SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 10.946}}, SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 10.7}, -300},
                SpawnAnimal{AnimalSpecies::chicken, {8.5, 1, 10.7}, 0, 0, 3000},
                SpawnAnimal{AnimalSpecies::cow, {8.5, 1, 11.75}}});
        w.step({PlayerAttackAnimal{who, {1}, 30}, PlayerAttackAnimal{who, {2}, 30}, PlayerAttackAnimal{who, {3}, 30},
                PlayerAttackAnimal{who, {4}, 30}, PlayerAttackAnimal{who, {5}, 30}});
        const auto hits = animal_results(w);
        require(hits.size() == 1 && hits[0].target.value == 1 &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 4,
                "only the first adult is close enough in survival");
        w.step({PlayerMode{who, 1}, PlayerAttackAnimal{who, {5}, 30}});
        require(animal_results(w).at(0).target.value == 5, "creative extends the nearest-point range");
        w.recover();
    }
}

CIRCUIT_TEST("a player snowball consumes only the active hand and sounds before the spawn on both releases") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t slot : {36, 45}) {
        Actions w(version, {}, portal_rules);
        const auto other = static_cast<std::uint8_t>(slot == 36 ? 45 : 36);
        const auto hand = [&] { return w.server->player(who)->slots[slot]; };
        const ItemStack pair{items::snowball, 2};
        const PlayerSnowball use{who, slot, -90, 0, 9190};
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, slot, pair}, SetPlayerSlot{who, other, pair}});
        w.step({use});
        const auto first = w.server->appearance(ow, {1}).value();
        require(first.kind == EntityKind::snowball && first.snowball().thrown && first.snowball().thrown->owner == who &&
                first.snowball().thrown->projectile.empty() && !first.snowball().thrown->left_owner &&
                first.position.y == feet.y + static_cast<double>(1.62f) - 0.1f &&
                first.velocity.x > 1.47 && first.velocity.x < 1.53 && std::abs(first.velocity.z) < .03,
                "eye, explicit yaw, spread, ordinary item and owner");
        const auto events = w.server->events();
        const auto sound = std::ranges::find(events, TraceKind::snowball_throw_sound, &TraceRecord::kind);
        require(sound != events.end() && events.end() - sound >= 5 && sound[0].a == 1 &&
                sound[0].b == ((68ull << 32) | 28) && sound[0].c >> 32 == 8 &&
                sound[1].kind == TraceKind::entity_spawned && sound[1].a == 1 &&
                sound[2].kind == TraceKind::entity_spawn_position && sound[3].kind == TraceKind::entity_spawn_velocity &&
                sound[4].kind == TraceKind::player_slot_changed, "throw, complete spawn, then committed hand");
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(sound[0].c));
        require(pitch >= .3333f && pitch <= .5f && hand() == ItemStack{items::snowball, 1} &&
                w.server->player(who)->slots[other] == pair, "a single consumption and one throw pitch");
        w.recover();
        w.step({PlayerMode{who, 2, true}, PlayerSneak{who}, use, use});
        const auto second = w.server->appearance(ow, {2}).value();
        require(second.velocity == first.velocity && std::abs(second.position.y - 2.17) < 1e-6 && hand().empty() &&
                w.saved.state.next_entity_id == 3 && of_kind(w.server->events(), TraceKind::snowball_throw_sound).size() == 1 &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1, "adventure, crouching and stale repeat");
        w.recover();
    }
}

CIRCUIT_TEST("a creative player snowball preserves components and rejects stale, spectator and non-hand input") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(version, {}, portal_rules);
        const auto patch = ComponentPatch::make(w.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        const ItemStack snow{items::snowball, 7, 0, patch};
        const PlayerSnowball use{who, 36, 0, -30, 87};
        w.step({PlayerPresence{who, {7.5, 1, 3.5}}, PlayerMode{who, 1}, SetPlayerSlot{who, 36, snow},
                SetPlayerSlot{who, 37, snow}});
        w.step({PlayerSnowball{who, 37, 90, 0, 0}, use});
        const auto launched = w.server->appearance(ow, {1}).value();
        require(launched.snowball().thrown && launched.snowball().thrown->projectile == ItemStack{items::snowball, 1, 0, patch} &&
                launched.velocity.y > .72 && launched.velocity.y < .78 && w.server->player(who)->slots[36] == snow &&
                of_kind(w.server->events(), TraceKind::player_slot_changed).empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1, "one custom ball, no creative cost");
        w.recover();
        w.step({SetPlayerSlot{who, 36, {items::stone, 4}}, use, SetPlayerSlot{who, 36, snow}, PlayerMode{who, 3}, use});
        require(w.saved.state.next_entity_id == 2 && of_kind(w.server->events(), TraceKind::snowball_throw_sound).empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 2, "recheck the stack and current mode");
        w.recover();
    }
}

CIRCUIT_TEST("egg throws check each active hand at execution and consume exactly one") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t slot : {36, 45}) {
        Actions w(version, {}, portal_rules);
        const auto other = static_cast<std::uint8_t>(slot == 36 ? 45 : 36);
        const ItemStack pair{items::egg, 2};
        const PlayerEgg use{who, slot, -90, 0, 9190};
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, slot, pair}, SetPlayerSlot{who, other, pair}});
        w.step({PlayerSnowball{who, slot, 90, 0, 9190}, use});
        const auto first = w.server->appearance(ow, {1}).value();
        require(first.kind == EntityKind::egg && first.egg().thrown && first.egg().thrown->owner == who &&
                first.egg().thrown->projectile.empty() && !first.egg().thrown->left_owner &&
                first.position.y == feet.y + static_cast<double>(1.62f) - 0.1f &&
                first.velocity.x > 1.47 && first.velocity.x < 1.53 && std::abs(first.velocity.z) < .03,
                "ordinary egg has explicit ownership and no component payload");
        const auto events = w.server->events();
        const auto sound = std::ranges::find(events, TraceKind::egg_throw_sound, &TraceRecord::kind);
        require(sound != events.end() && events.end() - sound >= 5 && sound[0].a == 1 &&
                sound[1].kind == TraceKind::entity_spawned && sound[1].a == 1 &&
                sound[2].kind == TraceKind::entity_spawn_position && sound[3].kind == TraceKind::entity_spawn_velocity &&
                sound[4].kind == TraceKind::player_slot_changed &&
                of_kind(events, TraceKind::command_rejected).size() == 1 &&
                w.server->player(who)->slots[slot] == ItemStack{items::egg, 1} && w.server->player(who)->slots[other] == pair,
                "a mismatched action cannot spend an egg, then sound, spawn and slot");
        w.recover();
        w.step({PlayerMode{who, 2, true}, PlayerSneak{who}, use, use});
        const auto second = w.server->appearance(ow, {2}).value();
        require(second.velocity == first.velocity && std::abs(second.position.y - 2.17) < 1e-6 &&
                w.server->player(who)->slots[slot].empty() && w.saved.state.next_entity_id == 3 &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1, "last egg, crouch and empty hand");
        w.recover();
    }
}

CIRCUIT_TEST("creative throws retain custom and colored eggs independently across restart") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto item : {items::egg, items::blue_egg, items::brown_egg}) {
        Actions w(version, {}, portal_rules);
        if (w.bundle.protocol == 769 && item != items::egg) continue;
        const auto patch = item == items::egg ? ComponentPatch::make(w.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {})
                                              : ComponentPatch{};
        const ItemStack stack{item, 7, 0, patch};
        const PlayerEgg use{who, 36, 0, -30, 87};
        w.step({PlayerPresence{who, {7.5, 1, 3.5}}, PlayerMode{who, 1}, SetPlayerSlot{who, 36, stack},
                SetPlayerSlot{who, 37, stack}});
        w.step({PlayerEgg{who, 37, 90, 0, 0}, use});
        const auto launched = w.server->appearance(ow, {1}).value();
        require(launched.egg().thrown && launched.egg().thrown->projectile == ItemStack{item, 1, 0, patch} &&
                launched.velocity.y > .72 && launched.velocity.y < .78 && w.server->player(who)->slots[36] == stack &&
                of_kind(w.server->events(), TraceKind::player_slot_changed).empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1, "only active slot launches one intact egg");
        w.recover();
        w.step({SetPlayerSlot{who, 36, {items::snowball, 4}}, use, SetPlayerSlot{who, 36, stack}, PlayerMode{who, 3}, use});
        require(w.saved.state.next_entity_id == 2 && of_kind(w.server->events(), TraceKind::egg_throw_sound).empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 2, "require actual eggs and a playing avatar");
        w.recover();
    }
}
CIRCUIT_TEST("a thrown egg recovers in flight then hatches and accepts seeds with the original identity") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(version, {}, portal_rules);
        const auto item = w.bundle.protocol == 772 ? items::blue_egg : items::egg;
        const auto variant = w.bundle.protocol == 772 ? ChickenVariant::cold : ChickenVariant::temperate;
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, {item, 2}},
                SetPlayerSlot{who, 45, {items::wheat_seeds, 2}}, command({11, 2, 3}, blocks::stone())});
        w.step({PlayerEgg{who, 36, -90, 0, 14}});
        const auto flight = storage::encode_checkpoint(w.saved);
        require(w.server->player(who)->slots[36] == ItemStack{item, 1} &&
                w.saved.state.level(ow).entities.at(0).kind == EntityKind::egg &&
                markers_beside_avatars(flight) == std::vector{113, 101}, "durable projectile before impact");
        w.recover();
        for (int i = 0; i < 3 && w.saved.state.level(ow).entities.at(0).kind == EntityKind::egg; ++i) w.step();
        const auto newborn = w.saved.state.level(ow).entities.at(0);
        const auto hatch = storage::encode_checkpoint(w.saved);
        require(newborn.id.value == 2 && newborn.kind == EntityKind::chicken && newborn.animal().hatched &&
                newborn.animal().variant == variant && newborn.animal().timers.age == -24000 &&
                w.saved.state.next_entity_id == 3 && markers_beside_avatars(hatch) == std::vector{113, 102, 72, 58},
                "the egg becomes one fresh baby with its own identifier");
        w.recover();
        w.step({PlayerUseAnimal{who, newborn.id, 1, true}});
        const auto& fed = w.saved.state.level(ow).entities.at(0);
        require(fed.id == newborn.id && fed.uuid == newborn.uuid && fed.animal().hatched &&
                fed.animal().variant == variant && fed.animal().timers.age > -23000 &&
                w.server->player(who)->slots[45] == ItemStack{items::wheat_seeds, 1} &&
                of_kind(w.server->events(), TraceKind::egg_hatched).empty(), "feed the baby exactly once");
        w.recover();
    }
}


CIRCUIT_TEST("eggs hatch in the thrower's level across two restarts and keep contacts local") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    for (const auto version : {"java-1.21.4", "java-1.21.8"})
        for (const auto host : {DimensionId::the_nether, DimensionId::the_end}) {
            Actions w(version, {}, portal_rules);
            // An open End also keeps its fight (179).
            const auto markers = [&](std::vector<std::int32_t> own) {
                if (host == DimensionId::the_end) own.insert(own.begin(), 179);
                return own;
            };
            const auto item = w.bundle.protocol == 772 ? items::brown_egg : items::egg;
            const auto variant = w.bundle.protocol == 772 ? ChickenVariant::warm : ChickenVariant::temperate;
            w.step({ticket(2, {}, 0)}, host);
            w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, 36, {item, 2}},
                    SetPlayerSlot{who, 45, {items::wheat_seeds, 2}}, command({11, 2, 3}, blocks::stone())}, host);
            constexpr PlayerEgg use{who, 36, -90, 0, 14};
            w.step({use});
            require(w.server->player(who)->slots[36] == ItemStack{item, 2} && w.saved.state.next_entity_id == 1,
                    "an addressed level must match the actor");
            w.step({use}, host);
            const auto before = storage::encode_checkpoint(w.saved);
            require(w.saved.state.level(host).entities.at(0).kind == EntityKind::egg &&
                    markers_beside_avatars(before) == markers({113, 103, 101}) &&
                    w.server->player(who)->slots[36] == ItemStack{item, 1}, "one local flight and one debit");
            w.recover();
            for (int i = 0; i < 3 && w.saved.state.level(host).entities.at(0).kind == EntityKind::egg; ++i) w.step();
            const auto chick = w.saved.state.level(host).entities.at(0);
            const auto after = storage::encode_checkpoint(w.saved);
            require(chick.kind == EntityKind::chicken && chick.id.value == 2 && chick.animal().hatched &&
                    chick.animal().variant == variant && chick.animal().timers.age == -24000 &&
                    markers_beside_avatars(after) == markers({113, 103, 102, 72, 58}) &&
                    w.saved.state.level(ow).entities.empty(), "one hatch in the correct dimension");
            w.recover();
            const PlayerUseAnimal feed{who, chick.id, 1, true};
            w.step({feed});
            require(w.server->player(who)->slots[45] == ItemStack{items::wheat_seeds, 2}, "no cross-level feed");
            w.step({feed}, host);
            const auto& fed = w.saved.state.level(host).entities.at(0);
            require(fed.uuid == chick.uuid && fed.animal().timers.age > -23000 && fed.animal().hatched &&
                    fed.animal().variant == variant && w.saved.state.next_entity_id == 3 &&
                    w.server->player(who)->slots[45] == ItemStack{items::wheat_seeds, 1}, "feed the original chick");
            w.recover();
        }
}

CIRCUIT_TEST("experience bottle throws use the active hand, lifted aim and an independent stream across recovery") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    const ItemStack pair{items::experience_bottle, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t slot : {36, 45}) {
        Actions w(version, {}, portal_rules);
        const auto other = static_cast<std::uint8_t>(slot == 36 ? 45 : 36);
        const PlayerBottle use{who, slot, 0, 0, 9190};
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, slot, pair}, SetPlayerSlot{who, other, pair}});
        w.step({PlayerEgg{who, slot, 90, 0, 9190}, use});
        const auto first = w.server->appearance(ow, {1}).value();
        const auto& thrown = first.experience_bottle().thrown;
        require(first.kind == EntityKind::experience_bottle && thrown && thrown->owner == who &&
                thrown->projectile.empty() && !thrown->left_owner && first.seeded &&
                first.position.y == feet.y + static_cast<double>(1.62f) - 0.1f &&
                std::abs(first.velocity.x) < .013 && std::abs(first.velocity.y - .2265) < .013 &&
                std::abs(first.velocity.z - .6624) < .013, "only the vertical component uses the lift");
        const auto events = w.server->events();
        const auto sound = std::ranges::find(events, TraceKind::bottle_throw_sound, &TraceRecord::kind);
        require(sound != events.end() && events.end() - sound >= 5 && sound->a == 1 &&
                sound[1].kind == TraceKind::entity_spawned && sound[1].a == 1 &&
                sound[2].kind == TraceKind::entity_spawn_position && sound[3].kind == TraceKind::entity_spawn_velocity &&
                sound[4].kind == TraceKind::player_slot_changed &&
                of_kind(events, TraceKind::command_rejected).size() == 1 &&
                w.server->player(who)->slots[slot] == ItemStack{items::experience_bottle, 1} &&
                w.server->player(who)->slots[other] == pair, "one launch spends one item after publishing the sound and ball");
        w.recover();
        w.step({PlayerMode{who, 2, true}, PlayerSneak{who}, use, use});
        const auto second = w.server->appearance(ow, {2}).value();
        require(second.velocity == first.velocity && second.own_random == first.own_random &&
                std::abs(second.position.y - 2.17) < 1e-6 && w.server->player(who)->slots[slot].empty() &&
                w.saved.state.next_entity_id == 3 && of_kind(w.server->events(), TraceKind::command_rejected).size() == 1,
                "same launch stream and lower stance, spent hand cannot throw again");
        w.recover();
    }
}

CIRCUIT_TEST("creative bottle throws keep a single component copy and recheck the actual stack and game mode") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(version, {}, portal_rules);
        const auto patch = ComponentPatch::make(w.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        const ItemStack stack{items::experience_bottle, 7, 0, patch};
        const PlayerBottle use{who, 36, -90, 20, 87};
        w.step({PlayerPresence{who, {7.5, 1, 3.5}}, PlayerMode{who, 1}, SetPlayerSlot{who, 36, stack},
                SetPlayerSlot{who, 37, stack}});
        w.step({PlayerBottle{who, 37, 90, 0, 0}, use});
        const auto projectile = w.server->appearance(ow, {1}).value();
        const auto& thrown = projectile.experience_bottle().thrown;
        require(thrown && thrown->projectile == ItemStack{items::experience_bottle, 1, 0, patch} &&
                std::abs(projectile.velocity.y) < .013 && std::abs(projectile.velocity.x - .7) < .013 &&
                w.server->player(who)->slots[36] == stack &&
                of_kind(w.server->events(), TraceKind::player_slot_changed).empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1, "pitch of twenty gives a level throw");
        w.recover();
        w.step({SetPlayerSlot{who, 36, {items::egg, 4}}, use, SetPlayerSlot{who, 36, stack}, PlayerMode{who, 3}, use});
        require(w.saved.state.next_entity_id == 2 && of_kind(w.server->events(), TraceKind::bottle_throw_sound).empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 2,
                "hand replacement and spectator mode suppress all effects");
        w.recover();
    }
}

CIRCUIT_TEST("a pearl retains the hand, heading and identity through flight, arrival and journal recovery") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    const ItemStack pair{items::ender_pearl, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t slot : {36, 45}) {
        Actions w(version, {}, portal_rules);
        const auto other = static_cast<std::uint8_t>(slot == 36 ? 45 : 36);
        const PlayerPearl use{who, slot, 0, 0, 9190};
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, slot, pair}, SetPlayerSlot{who, other, pair},
                place({8, 2, 8}, blocks::stone())});
        w.step({PlayerBottle{who, slot, 90, 0, 9190}, use});
        const auto first = w.server->appearance(ow, {1}).value();
        const auto& thrown = first.ender_pearl().thrown;
        require(first.kind == EntityKind::ender_pearl && thrown && thrown->owner == who &&
                thrown->projectile.empty() && !thrown->left_owner && first.seeded &&
                first.position.y == feet.y + static_cast<double>(1.62f) - 0.1f &&
                std::abs(first.velocity.x) < .027 && std::abs(first.velocity.y) < .027 &&
                std::abs(first.velocity.z - 1.5) < .027, "pearl uses the eye and ordinary throw velocity");
        const auto events = w.server->events();
        const auto sound = std::ranges::find(events, TraceKind::pearl_throw_sound, &TraceRecord::kind);
        require(sound != events.end() && events.end() - sound >= 5 && sound->a == 1 &&
                sound[1].kind == TraceKind::entity_spawned && sound[1].a == 1 &&
                sound[2].kind == TraceKind::entity_spawn_position && sound[3].kind == TraceKind::entity_spawn_velocity &&
                sound[4].kind == TraceKind::player_slot_changed &&
                of_kind(events, TraceKind::command_rejected).size() == 1 &&
                w.server->player(who)->slots[slot] == ItemStack{items::ender_pearl, 1} &&
                w.server->player(who)->slots[other] == pair, "throw and consume the selected stack");
        const auto flying = w.server->entity(ow, {1}).value();
        require(flying.uuid == first.uuid && flying.position.z > 4.9 && flying.ender_pearl().ticket_delay,
                "the first live turn differs from the spawn image and creates a ticket");
        w.recover();
        w.step();
        w.recover();
        w.step();
        const auto last = w.server->entity(ow, {1}).value().position;
        w.recover();
        w.step();
        const auto a = *w.server->player(who)->avatar;
        require(!w.server->entity(ow, {1}) && a.position == last && last.z < 8. && last.z > 7.5 &&
                a.living.health == 15 && of_kind(w.server->events(), TraceKind::pearl_arrival).size() == 1,
                "arrival uses the previous position and hurts exactly once");
        w.recover();
        w.step();
        require(w.server->player(who)->avatar->living.health == 15 &&
                of_kind(w.server->events(), TraceKind::pearl_arrival).empty(), "no duplicate impact on replay");
        w.recover();
    }
}

CIRCUIT_TEST("a recovered pearl continues its own stream into the endermite birth and first turn") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(version, {}, portal_rules);
        w.step({SetDifficulty{2}, PlayerPresence{who, feet}, PlayerMode{who, 1},
                SetPlayerSlot{who, 36, {items::ender_pearl, 1}}, place({8, 2, 8}, blocks::stone())});
        w.step({PlayerPearl{who, 36, 0, 0, 34}});
        const auto shot = w.server->entity(ow, {1}).value();
        require(shot.kind == EntityKind::ender_pearl && shot.own_random == 208476670200346ULL,
                "recorded spread and throw pitch");
        w.recover();
        for (int i = 0; i < 5 && w.server->entity(ow, {1}); ++i) w.step();
        const auto child = w.server->entity(ow, {2}).value();
        require(!w.server->entity(ow, {1}) && child.kind == EntityKind::endermite &&
                child.seeded && child.own_random == 178893454446436ULL && child.uuid != shot.uuid &&
                child.position == feet && !child.endermite().lifetime &&
                std::abs(child.endermite().head_yaw - 3.9933235f) < .000001f, "two draws after launch");
        w.recover();
        w.step();
        const auto next = w.server->entity(ow, {2}).value();
        require(next.uuid == child.uuid && next.endermite().lifetime == 1 && next.own_random == child.own_random,
                "a restored birth is not drawn twice");
        w.recover();
    }
}

CIRCUIT_TEST("creative pearls copy exactly one component-bearing item and respect stale hand and mode checks") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(version, {}, portal_rules);
        const auto patch = ComponentPatch::make(w.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        const ItemStack stack{items::ender_pearl, 7, 0, patch};
        const PlayerPearl use{who, 36, -90, 0, 87};
        w.step({PlayerPresence{who, {7.5, 1, 3.5}}, PlayerMode{who, 1}, SetPlayerSlot{who, 36, stack},
                SetPlayerSlot{who, 37, stack}});
        w.step({PlayerPearl{who, 37, 90, 0, 0}, use});
        const auto projectile = w.server->appearance(ow, {1}).value();
        const auto& thrown = projectile.ender_pearl().thrown;
        require(thrown && thrown->projectile == ItemStack{items::ender_pearl, 1, 0, patch} &&
                std::abs(projectile.velocity.y) < .027 && std::abs(projectile.velocity.x - 1.5) < .027 &&
                w.server->player(who)->slots[36] == stack &&
                of_kind(w.server->events(), TraceKind::player_slot_changed).empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 1, "creative retains stack");
        w.recover();
        w.step({SetPlayerSlot{who, 36, {items::egg, 4}}, use, SetPlayerSlot{who, 36, stack}, PlayerMode{who, 3}, use});
        require(w.saved.state.next_entity_id == 2 && of_kind(w.server->events(), TraceKind::pearl_throw_sound).empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 2,
                "hand replacement and spectator mode suppress all effects");
        w.recover();
    }
}

CIRCUIT_TEST("splash potion flight keeps one stack through restart and applies only once at the ground") {
    constexpr Vec3 feet{8.5, 1, 3.5};
    constexpr std::uint32_t argb = 0xff4c2e87;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (std::uint8_t slot : {36, 45}) {
        auto data = std::make_shared<GameData>();
        data->splash_effects_of = [](const ItemStack& stack) -> std::optional<GameData::SplashEffects> {
            if (stack.item != items::splash_potion) return {};
            return GameData::SplashEffects{{{6, {0, 1}}, {0, {0, 3600}}, {1, {0, 20}}}, argb, false, true};
        };
        Actions w(version, data, portal_rules);
        const auto patch = slot == 36 ? ComponentPatch{} :
            ComponentPatch::make(w.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        const ItemStack stack{items::splash_potion, 1, 0, patch};
        const auto other = static_cast<std::uint8_t>(slot == 36 ? 45 : 36);
        const PlayerSplash use{who, slot, 0, 90, 9190};
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0}, SetPlayerSlot{who, slot, stack},
                SetPlayerSlot{who, other, stack}, place({8, 0, 3}, blocks::stone())});
        w.step({use, use});
        const auto first = w.server->appearance(ow, {1}).value();
        const auto& thrown = first.splash().thrown;
        require(first.kind == EntityKind::splash && thrown && thrown->owner == who && thrown->projectile == stack &&
                first.position.y == feet.y + static_cast<double>(1.62f) - 0.1f &&
                std::abs(first.velocity.y + .5) < .01 && std::abs(first.velocity.x) < .01 &&
                std::abs(first.velocity.z) < .01, "downward throw from the eye");
        const auto events = w.server->events();
        const auto sound = std::ranges::find(events, TraceKind::splash_throw_sound, &TraceRecord::kind);
        require(sound != events.end() && events.end() - sound >= 5 && sound->a == 1 &&
                sound[1].kind == TraceKind::entity_spawned && sound[2].kind == TraceKind::entity_spawn_position &&
                sound[3].kind == TraceKind::entity_spawn_velocity && sound[4].kind == TraceKind::player_slot_changed &&
                of_kind(events, TraceKind::command_rejected).size() == 1 && w.server->player(who)->slots[slot].empty() &&
                w.server->player(who)->slots[other] == stack, "only the first survival throw spends a bottle");
        w.recover();
        for (int n = 0; n < 6 && w.server->entity(ow, {1}); ++n) w.step();
        const auto hits = of_kind(w.server->events(), TraceKind::splash_hit);
        const auto sources = of_kind(w.server->events(), TraceKind::player_splash_source);
        const auto updates = of_kind(w.server->events(), TraceKind::player_splash_effect);
        require(updates.size() == 1 && updates[0].a == who.hi && updates[0].b == who.lo, "one visible effect");
        const splash_effect::level applied{updates[0].c};
        require(applied.id() == 0 && applied.amplifier() == 0 && applied.added() && !applied.ambient() &&
                applied.particles() && applied.icon() && applied.duration() > 3500 && applied.duration() <= 3600,
                "snapshot the actual level before a later countdown");
        const auto inventory = w.server->player(who).value();
        const auto& avatar = *inventory.avatar;
        require(!w.server->entity(ow, {1}) && hits.size() == 1 && hits[0].a == 1 && hits[0].b == 2007 &&
                hits[0].c == argb && sources.size() == 1 && sources[0].a == who.hi && sources[0].b == who.lo &&
                sources[0].c == 1 && avatar.living.health == 14 && avatar.living.effects.size() == 1 &&
                avatar.living.effects.front().id == 0 && avatar.living.effects.front().levels.front().duration > 3500,
                "one direct magic hit, speed, no twenty-tick slowness");
        w.recover();
        w.step();
        require(of_kind(w.server->events(), TraceKind::splash_hit).empty() &&
                of_kind(w.server->events(), TraceKind::player_splash_source).empty() &&
                w.server->player(who)->avatar->living.health == 14, "no duplicate impact after recovery");
        w.recover();
    }
}

CIRCUIT_TEST("splash potion launch validates the held item and decoded contents before allocating an ID") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto data = std::make_shared<GameData>();
        data->splash_effects_of = [](const ItemStack& stack) -> std::optional<GameData::SplashEffects> {
            if (!stack.components.empty()) return {};
            return GameData::SplashEffects{};
        };
        Actions w(version, data, portal_rules);
        const auto patch = ComponentPatch::make(w.bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {});
        const ItemStack plain{items::splash_potion, 1};
        const ItemStack bad{items::splash_potion, 1, 0, patch};
        const PlayerSplash use{who, 36, -90, 0, 87};
        w.step({PlayerPresence{who, {7.5, 1, 3.5}}, PlayerMode{who, 1}, SetPlayerSlot{who, 36, bad},
                SetPlayerSlot{who, 37, plain}});
        w.step({PlayerSplash{who, 37, 90, 0, 7}, use, SetPlayerSlot{who, 36, {items::potion, 1}}, use});
        require(w.saved.state.next_entity_id == 1 && of_kind(w.server->events(), TraceKind::splash_throw_sound).empty() &&
                of_kind(w.server->events(), TraceKind::command_rejected).size() == 3, "rejected without effects");
        w.step({SetPlayerSlot{who, 36, plain}, use, use});
        require(w.saved.state.next_entity_id == 3 && w.server->player(who)->slots[36] == plain &&
                of_kind(w.server->events(), TraceKind::splash_throw_sound).size() == 2 &&
                w.server->appearance(ow, {2})->splash().thrown->projectile == plain,
                "creative throws keep the original and launch separate stacks");
        w.recover();
    }
}

CIRCUIT_TEST("fishing WAL replays frozen casts and cuts only lines present at disconnect or restart") {
    constexpr Vec3 feet{6.5, 1, 3.5};
    constexpr PlayerFishing use{who, 36, 0, 0, 372};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Actions w(game, {}, portal_rules);
        w.step({PlayerPresence{who, feet}, PlayerMode{who, 0},
                SetPlayerSlot{who, 36, {items::fishing_rod, 1}}});
        w.recover();
        auto live = runtime::server_engine_factory()(w.bundle, 13, w.options, &w.saved.state);
        w.step({use, use, use});
        const auto& input = w.journal.back().commands;
        const auto cast = live->apply_command_prefix({input[0]});
        const auto reel = live->apply_command_prefix({input[1]});
        const auto recast = live->apply_command_prefix({input[2]});
        require(cast.fishing_entities.size() == 1 && recast.fishing_entities.size() == 1 &&
                reel.fishing_entities.empty() && cast.fishing_entities[0].id.value == 1 &&
                recast.fishing_entities[0].id.value == 2 && recast.fishing_entities[0].tick_count == 0 &&
                recast.fishing_entities[0].fishing().owner == who &&
                of_kind(reel.events, TraceKind::entity_removed).size() == 1 &&
                of_kind(reel.events, TraceKind::fishing_reel).size() == 1, "one line across three frozen inputs");
        live->advance({});
        const auto& bodies = w.saved.state.level(ow).entities;
        require(live->dump() == w.saved.state && live->events() == w.server->events() &&
                bodies.size() == 1 && bodies.front().id.value == 2 && bodies.front().tick_count == 1,
                "the surviving line advances once when time resumes");
        w.recover();
        live = runtime::server_engine_factory()(w.bundle, 13, w.options, &w.saved.state);
        w.step({PlayerPresence{who, {}, false, false}, PlayerPresence{who, feet}});
        const auto& reconnect = w.journal.back().commands;
        (void)live->apply_command_prefix({reconnect.front()});
        (void)live->apply_command_prefix({reconnect.back()});
        live->advance({});
        const auto cuts = of_kind(live->events(), TraceKind::entity_removed);
        require(cuts.size() == 1 && cuts[0].a == 2 && cuts[0].key.phase == Phase::chunks &&
                cuts[0].key.root == 6 && live->dump() == w.saved.state && w.saved.state.level(ow).entities.empty() &&
                of_kind(live->events(), TraceKind::fishing_reel).empty(), "reconnect does not inherit a stale line");
        w.recover();
        w.step({use});
        w.recover();
        require(w.saved.state.level(ow).entities.size() == 1, "journal replay alone preserves the active line");
        w.step({LevelsStarted{}});
        require(w.saved.state.level(ow).entities.empty() && w.server->player(who)->slots[36].damage == 0 &&
                of_kind(w.server->events(), TraceKind::fishing_reel).empty(), "a server restart silently cuts the line");
        w.recover();
        w.step({use});
        require(of_kind(w.server->events(), TraceKind::fishing_cast).size() == 1,
                "the restored owner index permits a new cast");
        w.recover();
    }
}
} // namespace
