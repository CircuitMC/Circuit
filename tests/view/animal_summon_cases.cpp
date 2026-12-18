// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/animal_summon.hpp"
#include <circuit/contracts/replay.hpp>

namespace circuit::test::avatar {
namespace {
constexpr std::string_view stationary = "NoAI:1b,NoGravity:1b,PersistenceRequired:1b";

CIRCUIT_TEST("stationary animal summon records exact positions and timers in admission order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command("summon minecraft:chicken 2 -60 1 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b,Age:-24000,InLove:0,EggLayTime:6800}");
        h.command("summon chicken 2.5 -60.0 4.5 {PersistenceRequired:1b, EggLayTime:0, Age:0, NoAI:1b, NoGravity:1b}");
        h.command("summon cow -3 0 -1 {NoAI:1b,NoGravity:1b, PersistenceRequired:1b,Age:-2147483648,InLove:2147483647}");
        h.command("summon minecraft:sheep 13 -60 1 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b,Age:-24000,Color:0b,Sheared:0b}");
        h.command("summon sheep 13.0 -60 4.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b}");
        h.command(R"(summon chicken 2.5 -60 11.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b,Age:32000,EggLayTime:8200,variant:"minecraft:temperate"})");
        h.command(R"(summon minecraft:cow 8.5 -60 11.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b,variant:"minecraft:temperate"})");
        h.sessions.process(h.network, h.out, *h.engine);
        std::vector<SpawnAnimal> expected{
            {AnimalSpecies::chicken, {2.5, -60, 1.5}, -24000, 0, 6800},
            {AnimalSpecies::chicken, {2.5, -60, 4.5}, 0, 0, 0},
            {AnimalSpecies::cow, {-2.5, 0, -0.5}, INT32_MIN, INT32_MAX},
            {AnimalSpecies::sheep, {13.5, -60, 1.5}, -24000},
            {AnimalSpecies::sheep, {13, -60, 4.5}}};
        if (h.bundle.protocol == 772) {
            expected.push_back({AnimalSpecies::chicken, {2.5, -60, 11.5}, 32000, 0, 8200});
            expected.push_back({AnimalSpecies::cow, {8.5, -60, 11.5}});
        }
        const TickInput tick{2, h.queue.drain()};
        require(tick.commands.size() == expected.size(), "one typed input per supported command");
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto& c = tick.commands[i];
            require(c.dimension == level && std::get_if<SpawnAnimal>(&c.body) &&
                    std::get<SpawnAnimal>(c.body) == expected[i], "species, centered block coordinates and signed timers");
        }
        const ReplayLog replay{version, std::string(player_rules), 7, {tick}, std::string(h.bundle.rules->block_registry)};
        require(decode_replay(encode_replay(replay).value()) == replay, "typed commands survive replay");
    }
}

CIRCUIT_TEST("stationary animal summon refuses unsupported behavior and malformed data before admission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto next = h.queue.next_admission();
        const auto reject = [&](std::string_view text) {
            h.command(text);
            h.sessions.process(h.network, h.out, *h.engine);
            require(!h.queue.size() && h.queue.next_admission() == next, text);
        };
        reject("summon chicken 5.5 0 1.5");
        reject("summon cow 5.5 0 1.5 {NoAI:1b,NoGravity:1b}");
        reject("summon cow 5.5 0 1.5 {NoAI:1b,NoGravity:1b,PersistenceRequired:0b}");
        reject("summon cow 5.5 0 1.5 {NoAI:0b,NoGravity:1b,PersistenceRequired:1b}");
        reject("summon cow 5.5 0 1.5 {NoAI:1b,NoGravity:0b,PersistenceRequired:1b}");
        reject("summon cow 5.5 0 1.5 {NoAI:1b,PersistenceRequired:1b}");
        reject("summon cow 5.5 0 1.5 {NoGravity:1b,PersistenceRequired:1b}");
        for (auto suffix : {",NoAI:1b}", ",InLove:3,InLove:3}", ",Age:1,Age:2}", ",Age:2147483648}",
                            ",InLove:-2147483649}", ",Age:01}", ",Age:1.5}", ",Age:1b}", ",Age:1 2}",
                            ",EggLayTime:4}", ",Motion:[0d,0d,0d]}", R"(,Tags:["x"]})",
                            R"(,variant:"minecraft:cold"})", ",Color:0b}", ",Sheared:0b}", ",}", " ", " } tail"}) {
            reject(std::string("summon cow 5.5 0 1.5 {") + std::string(stationary) + suffix);
        }
        for (auto suffix : {"}", ",EggLayTime:0,EggLayTime:1}", ",EggLayTime:2147483648}", ",EggLayTime:1,Color:0b}"})
            reject(std::string("summon chicken 5.5 0 1.5 {") + std::string(stationary) + suffix);
        for (auto suffix : {",Color:4b}", ",Sheared:1b}", ",Sheared:0b,Sheared:0b}", R"(,variant:"minecraft:temperate"})"})
            reject(std::string("summon sheep 5.5 0 1.5 {") + std::string(stationary) + suffix);
        for (auto pos : {"NaN 0 2", "1e3 0 2", "1.2.3 0 2", "~ 0 2", "0 -65 2", "0 320 2", "30000000 0 2", "4096 0 2"})
            reject(std::string("summon cow ") + pos + " {" + std::string(stationary) + "}");
    }
}

CIRCUIT_TEST("stationary animal summon requires the enabled player command path and preserves identities on reload") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) for (bool enabled : {false, true}) {
            Host h(version, rules, nullptr, 1, enabled);
            h.join();
            h.tick();
            const auto before = h.engine->dump().next_entity_id;
            h.command("summon minecraft:cow 4 0 4 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b,Age:-100}");
            h.tick();
            const auto saved = h.engine->dump();
            const auto& animals = saved.overworld().entities;
            if (!enabled || rules != player_rules) {
                require(animals.empty() && saved.next_entity_id == before, "no allocation when unavailable");
                continue;
            }
            require(animals.size() == 1 && animals.front().kind == EntityKind::cow, "a stationary cow was created");
            const auto& cow = animals.front();
            require(cow.animal().no_gravity && cow.animal().timers.no_ai && cow.position == Vec3{4.5, 0, 4.5} &&
                    cow.uuid != entity::Uuid{}, "persistent position, flags and identity");
            Host reopened(version, rules, &saved, 1, enabled);
            require(reopened.engine->dump().overworld().entities == animals, "restore the saved animal");
        }
    }
}

constexpr std::string_view controlled =
    R"(NoAI:0b,NoGravity:1b,PersistenceRequired:1b,attributes:[{id:"minecraft:movement_speed",base:0.0d}])";

CIRCUIT_TEST("zero-speed cows use a distinct portal history without changing stationary summons") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto parse = [&](const VersionBundle& chosen, std::string_view text) {
            const std::array<std::string_view, 4> args{"4.5", "-60", "9.5", text};
            return view::animal_summon(chosen, AnimalSpecies::cow, args);
        };
        const std::string data = "{" + std::string(controlled) + ",Age:0,InLove:0}";
        const SpawnAnimal adult{AnimalSpecies::cow, {4.5, -60, 9.5}, 0, 0, {}, true};
        require(parse(bundle, data) == adult, "explicit AI and zero base");
        auto aged = adult;
        aged.age = 120;
        require(parse(bundle, R"({attributes: [ {base:0d, id:"minecraft:movement_speed"} ], Age:120, PersistenceRequired:1b, NoGravity:1b})") == aged,
                "either order, omitted NoAI, extra whitespace");
        auto willing = adult;
        willing.in_love = 240;
        require(parse(bundle, "{" + std::string(controlled) + ",InLove:240}") == willing, "nonnegative love");
        const auto temperate = parse(bundle, "{" + std::string(controlled) + R"(,variant:"minecraft:temperate"})");
        require(bundle.protocol == 772 ? temperate == adult : !temperate, "edition-specific variant");
        auto missing = bundle;
        missing.rules.reset();
        require(!parse(missing, data), "an unselected rule set cannot opt in");
        for (auto rules : {player_rules, identity_rules})
            require(!parse(**BundleRegistry::select_for_replay(version, rules), data), "older parser");
        const auto legacy = parse(bundle, "{" + std::string(stationary) + ",Age:-100}");
        require(legacy && !legacy->controlled_cow && legacy->age == -100, "unchanged stationary path");
    }
}

CIRCUIT_TEST("only an authorized live player queues the controlled cow on v15") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const std::string command = "summon minecraft:cow 4 0 4 {" + std::string(controlled) + ",InLove:240}";
        const auto submit = [&](std::string_view rules, bool allow, view::ChunkProjection layout) {
            Host h(version, rules, nullptr, 1, allow, {}, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), layout);
            h.join();
            h.tick();
            const auto next = h.queue.next_admission();
            h.command(command);
            h.sessions.process(h.network, h.out, *h.engine);
            const TickInput input{2, h.queue.drain()};
            if (!allow || rules != portal_rules || layout != view::ChunkProjection::current) {
                require(input.commands.empty() && h.queue.next_admission() == next, "no admission or identity");
                return;
            }
            const SpawnAnimal adult{AnimalSpecies::cow, {4.5, 0, 4.5}, 0, 240, {}, true};
            require(input.commands == std::vector<Command>{{next, adult, level}} &&
                    h.queue.next_admission() == next + 1, "one controlled cow");
            const ReplayLog replay{version, std::string(portal_rules), 7, {input}, std::string(h.bundle.rules->block_registry)};
            require(check_replay_rules(replay, h.bundle) && decode_replay(encode_replay(replay).value()) == replay,
                    "authorized controlled history");
        };
        submit(portal_rules, true, view::ChunkProjection::current);
        submit(portal_rules, true, view::ChunkProjection::first_generation);
        submit(player_rules, true, view::ChunkProjection::current);
        submit(portal_rules, false, view::ChunkProjection::current);
    }
}

CIRCUIT_TEST("ambiguous and unrepresentable cow attributes cannot consume admissions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto next = h.queue.next_admission();
        const auto reject = [&](std::string_view text) {
            h.command(text);
            h.sessions.process(h.network, h.out, *h.engine);
            require(h.queue.next_admission() == next && !h.queue.size(), text);
        };
        for (auto suffix : {",Age:-1", ",InLove:-1", ",Age:1,InLove:1", ",EggLayTime:20", ",NoAI:1b",
                            ",NoAI:0b", ",PersistenceRequired:1b", ",NoGravity:1b", R"(,variant:"minecraft:cold")",
                            R"(,attributes:[{id:"minecraft:movement_speed",base:0d}])", ",Age:0,Age:0", ",", "}x"}) {
            reject("summon cow 4 0 4 {" + std::string(controlled) + suffix + "}");
        }
        for (auto fields : {R"(Attributes:[{id:"minecraft:movement_speed",base:0d}])", "attributes:[]",
                            R"(attributes:[{id:"minecraft:movement_speed",base:0.25d}])",
                            R"(attributes:[{id:"minecraft:movement_speed",base:0.0f}])",
                            R"(attributes:[{id:"minecraft:movement_speed",base:0d,base:0d}])",
                            R"(attributes:[{id:"minecraft:movement_speed",base:0d,id:"minecraft:movement_speed"}])",
                            R"(attributes:[{id:"minecraft:movement_speed",base:0d,modifiers:[]}])",
                            R"(attributes:[{id:"minecraft:movement_speed",base:0d},{}])",
                            R"(attributes:[{id:"minecraft:movement_speed",base:0d})",
                            R"(attributes:[{id:"minecraft:movement_speed",base:0d}]extra)",
                            R"(attributes:[{id:"minecraft:movement_speed"}])",
                            R"(attributes:[{id:"minecraft:scale",base:0d}])",
                            R"(NoAI:1b,attributes:[{id:"minecraft:movement_speed",base:0d}])"}) {
            reject(std::string("summon cow 4 0 4 {NoGravity:1b,PersistenceRequired:1b,") + fields + "}");
        }
        for (auto start : {"chicken 4 0 4", "sheep 4 0 4", "cow 4096 0 4", "cow 4 -65 4"})
            reject(std::string("summon ") + start + " {" + std::string(controlled) + "}");
        reject("summon cow 4 0 4 {NoGravity:1b,PersistenceRequired:1b,NoAI:0b}");
        reject(R"(summon cow 4 0 4 {NoAI:0b,NoGravity:1b,attributes:[{id:"minecraft:movement_speed",base:0d}]})");
        reject(R"(summon cow 4 0 4 {NoAI:0b,PersistenceRequired:1b,attributes:[{id:"minecraft:movement_speed",base:0d}]})");
    }
}
} // namespace
} // namespace circuit::test::avatar
