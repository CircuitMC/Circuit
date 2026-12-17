// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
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
} // namespace
} // namespace circuit::test::avatar
