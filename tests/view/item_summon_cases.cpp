// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/item_summon.hpp"
#include <circuit/contracts/replay.hpp>
#include <cmath>

namespace circuit::test::avatar {
namespace {
constexpr std::string_view ticking_item =
    R"(summon minecraft:item 5 -50 9 {Item:{id:"minecraft:stone",count:1},PickupDelay:10000})";

CIRCUIT_TEST("operator item summon retains absolute coordinates, stack and counter limits in history") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command(ticking_item);
        h.command(R"(summon item 11.0 -50.5 2 {PickupDelay:32767, Age:-32768, Item:{count:2,id:"minecraft:dirt"}})");
        h.command(R"(summon minecraft:item -4 -50 5 {Item:{id:"minecraft:stone",count:64}, PickupDelay:3, Age:101})");
        h.command(R"(summon item 13 -50 13 {Item:{id:"minecraft:stone",count:1},PickupDelay:0,Age:0})");
        h.command(R"(summon item -4.0 0 -3 { Age : 32767 , Item : { count : 1 , id : "minecraft:stone" }, PickupDelay:0 })");
        h.sessions.process(h.network, h.out, *h.engine);
        const std::vector<SpawnItem> expected{
            {{5.5, -50, 9.5}, {}, {items::stone, 1}, 10000, 0, true},
            {{11., -50.5, 2.5}, {}, {items::by_name("minecraft:dirt").value(), 2}, 32767, -32768, true},
            {{-3.5, -50, 5.5}, {}, {items::stone, 64}, 3, 101, true},
            {{13.5, -50, 13.5}, {}, {items::stone, 1}, 0, 0, true},
            {{-4., 0, -2.5}, {}, {items::stone, 1}, 0, 32767, true}};
        const TickInput tick{2, h.queue.drain()};
        require(tick.commands.size() == expected.size(), "one input per accepted stack");
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto& c = tick.commands[i];
            require(c.dimension == level && contracts::get_if<SpawnItem>(&c.body) &&
                    contracts::get<SpawnItem>(c.body) == expected[i], "command provenance and unchanged contents");
        }
        const ReplayLog replay{version, std::string(player_rules), 7, {tick}, std::string(h.bundle.rules->block_registry)};
        require(decode_replay(encode_replay(replay).value()) == replay, "item commands survive replay");
    }
}

CIRCUIT_TEST("operator item summon preserves explicit three-axis motion and ordinary omitted counters") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command(R"(summon item 1 -56 1 {Item:{id:"minecraft:oak_boat"}})");
        h.command(R"(summon item 4 -56 5 {Item:{id:"minecraft:bucket"},PickupDelay:17})");
        h.command(R"(summon item 7 -56 9 {Item:{id:"minecraft:clay_ball",count:64}})");
        h.command(R"(summon item 1 -56 13 {Item:{id:"minecraft:dirt"},Motion:[-0.0d,-0.0d,-0.0d]})");
        h.command(R"(summon item 10 -56 13 {Item:{id:"minecraft:dirt"},Motion:[0.125d,0.25d,-0.125d]})");
        h.command(R"(summon item 1 -54 6 {Motion:[ 1d , 0d , -1d ],Item:{id:"minecraft:stone",count:1}})");
        h.command(R"(summon item 12 -54 6 {Item:{id:"minecraft:stone"},Motion:[-1D,1D,0D]})");
        h.command(R"(summon item 7 -56 13 {Item:{id:"minecraft:dirt"},Motion:[0.0,0.0,-0.0]})");
        // Official servers add the namespace (tests/fixtures/commands/damage-*.txt).
        h.command(R"(summon item 3 -56 13 {Item:{id:"stone",count:1}})");
        h.sessions.process(h.network, h.out, *h.engine);
        const std::vector<SpawnItem> expected{
            {{1.5, -56, 1.5}, {}, {items::oak_boat, 1}, 0, 0, true},
            {{4.5, -56, 5.5}, {}, {items::bucket, 1}, 17, 0, true},
            {{7.5, -56, 9.5}, {}, {items::clay_ball, 64}, 0, 0, true},
            {{1.5, -56, 13.5}, {}, {items::dirt, 1}, 0, 0, true},
            {{10.5, -56, 13.5}, {.125, .25, -.125}, {items::dirt, 1}, 0, 0, true},
            {{1.5, -54, 6.5}, {1, 0, -1}, {items::stone, 1}, 0, 0, true},
            {{12.5, -54, 6.5}, {-1, 1, 0}, {items::stone, 1}, 0, 0, true},
            {{7.5, -56, 13.5}, {}, {items::dirt, 1}, 0, 0, true},
            {{3.5, -56, 13.5}, {}, {items::stone, 1}, 0, 0, true}};
        const auto commands = h.queue.drain();
        require(commands.size() == expected.size(), "all supported item shapes");
        for (std::size_t i = 0; i < expected.size(); ++i) {
            const auto& item = contracts::get<SpawnItem>(commands[i].body);
            require(item == expected[i], "known stack defaults and exact motion");
            for (auto v : {item.velocity.x, item.velocity.y, item.velocity.z})
                require(v != 0.0 || !std::signbit(v), "zero launch speed is normalized");
        }
    }
}

CIRCUIT_TEST("operator item summon rejects malformed, unsupported and repeated fields before admission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto next = h.queue.next_admission();
        const auto reject = [&](const std::string& text) {
            h.command(text);
            h.sessions.process(h.network, h.out, *h.engine);
            require(h.queue.size() == 0 && h.queue.next_admission() == next, text);
        };
        const std::string prefix = "summon item 5 -50 9 ";
        const std::string data = R"({Item:{id:"minecraft:stone",count:1},PickupDelay:10000})";
        for (auto fields : {"", "{}", "{Item:{}}", "{PickupDelay:1}", R"({Item:{id:"minecraft:stone",id:"minecraft:stone"}})",
                            "{Item:{count:1},PickupDelay:0}", R"({Item:{id:"minecraft:stone"},PickupDelay:0,PickupDelay:0})",
                            R"({Item:{id:"minecraft:air"},Item:{id:"minecraft:stone"}})",
                            R"({Item:{id:"minecraft:stone",count:1},Item:{id:"minecraft:stone",count:1},PickupDelay:0})"})
            reject(prefix + fields);
        for (auto stack : {R"(id:"minecraft:unknown",count:1)", R"(id:"minecraft:air",count:1)", "id:stone,count:1",
                           R"(id:"minecraft:stone,count:1)", R"(id:"minecraft:stone"u,count:1)",
                           R"(id:"minecraft:stone",id:"minecraft:dirt",count:1)", R"(id:"minecraft:egg",count:17)",
                           R"(id:"minecraft:oak_boat",count:2)", R"(id:"minecraft:bucket",count:17)",
                           R"(id:"minecraft:clay_ball",count:65)", R"(id:"minecraft:stone",count:1,components:{})",
                           R"(id:"minecraft:stone",count:1,extra:1)", R"(id:"minecraft:stone",count:1,count:1)",
                           R"(id:{"minecraft:stone"},count:1)"})
            reject(prefix + "{Item:{" + stack + "},PickupDelay:0}");
        for (auto count : {"0", "-1", "65", "256", "32767", "4294967297", "01", "1.0", "1b", "1 2", "1,", "1}}"})
            reject(prefix + R"({Item:{id:"minecraft:stone",count:)" + count + "},PickupDelay:0}");
        for (auto fields : {"PickupDelay:-1", "PickupDelay:32768", "PickupDelay:65536", "PickupDelay:0,PickupDelay:0",
                            "PickupDelay:1,Age:-32769", "PickupDelay:1,Age:32768", "PickupDelay:1,Age:0,Age:1",
                            "PickupDelay:0,Age:4294967296", "PickupDelay:0,Age:1s", "PickupDelay:0,Age:{}",
                            "Motion:[0d,0d,0d],Motion:[0d,0d,0d]", "PickupDelay:0,Health:5s", "PickupDelay:0,Fire:0",
                            "PickupDelay:0,Tags:[]", "PickupDelay:0,Item:{}", "PickupDelay:1,"})
            reject(prefix + R"({Item:{id:"minecraft:stone",count:1},)" + fields + "}");
        for (auto motion : {"[]", "[0d,0d]", "[0d,0d,0d,0d]", "[0d,0d,0d,]", "[0d,0d,0d", "[0d,,0d]",
                            "[0,0,0]", "[0d,0f,0d]", "[0d,0d,0]", "[0d,0d,0.1d] tail", "[0d,0d,0.1d]]",
                            "[0d,0d,NaNd]", "[infd,0d,0d]", "[0d,1e4d,0d]", "[0d,0d,2d]", "[0d,0d,-2d]",
                            "[1.0000000000000002d,0d,0d]", "[0d,-1.0000000000000002d,0d]", "[0d,0d,000d]",
                            "[0d,0d,0..0d]", "{0d,0d,0d}", "[B;0b,0b,0b]", "[0d,0d,0d] extra"})
            reject(prefix + R"({Item:{id:"minecraft:stone"},Motion:)" + motion + "}");
        for (auto pos : {"NaN 0 2", "1e3 0 2", "1.2.3 0 2", "~ 0 2", "0 -65 2", "0 320 2", "30000000 0 2", "4096 0 2"})
            reject(std::string("summon item ") + pos + " " + data);
        reject(prefix + data.substr(0, data.size() - 1));
        reject(prefix + data + " tail");
        reject(prefix + data + "}");
        reject(prefix + R"({Item:{id:"minecraft:stone",count:)" + std::string(140, '9') + "},PickupDelay:0}");
        reject("summon item " + std::string(140, '9') + " 0 0 " + data);
        const auto egg = prefix + R"({Item:{id:"minecraft:blue_egg",count:16}})";
        if (h.bundle.protocol == 769) {
            reject(egg);
        } else {
            h.command(egg);
            h.sessions.process(h.network, h.out, *h.engine);
            const auto commands = h.queue.drain();
            require(commands.size() == 1 && contracts::get<SpawnItem>(commands.front().body).stack ==
                    ItemStack{items::by_name("minecraft:blue_egg").value(), 16}, "version-specific item table");
        }
    }
}

CIRCUIT_TEST("only an authorized v15 summon can queue an explicit item gravity flag") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules, portal_rules}) for (bool enabled : {false, true}) {
            Host h(version, rules, nullptr, 1, enabled);
            h.join();
            h.tick();
            const auto first = h.queue.next_admission();
            for (auto fields : {"NoGravity:1b,NoGravity:0b", "NoGravity:0b,NoGravity:1b", "NoGravity:2b",
                                "NoGravity:1b,Age:32768", "NoGravity:1b,Motion:[0d,-2d,0d]"}) {
                h.command(std::string(R"(summon item 1 -56 1 {Item:{id:"minecraft:stone"},)") + fields + "}");
            }
            h.command(R"(summon item 4096 0 2 {NoGravity:1b,Item:{id:"minecraft:stone"}})");
            h.sessions.process(h.network, h.out, *h.engine);
            require(!h.queue.size() && h.queue.next_admission() == first, "invalid or unloaded summons reserve no ID");
            h.command(R"(summon minecraft:item 1 -56 1 {NoGravity:1b,Item:{id:"minecraft:stone"}})");
            h.command(R"(summon item 4 -56 5 {Item:{id:"minecraft:dirt",count:2}, NoGravity : 0b })");
            h.command(R"(summon item 1 -56 13 {Age:-32768, Motion:[0.125d,0d,-0.125d], Item:{id:"minecraft:dirt"},PickupDelay:32767,NoGravity:1b})");
            h.sessions.process(h.network, h.out, *h.engine);
            const TickInput tick{2, h.queue.drain()};
            if (!enabled || rules != portal_rules) {
                require(tick.commands.empty() && h.queue.next_admission() == first, "both explicit values require v15 and permission");
                continue;
            }
            const std::array<SpawnItem, 3> expected{{
                {{1.5, -56, 1.5}, {}, {items::stone, 1}, 0, 0, true, true},
                {{4.5, -56, 5.5}, {}, {items::dirt, 2}, 0, 0, true},
                {{1.5, -56, 13.5}, {0.125, 0, -0.125}, {items::dirt, 1}, 32767, -32768, true, true}}};
            require(tick.commands.size() == expected.size(), "each valid summon is admitted once");
            for (std::size_t j = 0; j < expected.size(); ++j) {
                const auto& c = tick.commands[j];
                require(c.admission == first + j && c.dimension == level && contracts::get<SpawnItem>(c.body) == expected[j],
                        "gravity is independent of motion, timers and stack");
            }
            const ReplayLog log{version, std::string(rules), 7, {tick}, std::string(h.bundle.rules->block_registry)};
            require(check_replay_rules(log, h.bundle).has_value() && decode_replay(encode_replay(log).value()) == log,
                    "accepted items are replayable without losing the gravity bit");
        }
    }
}

CIRCUIT_TEST("item summon parses only an explicit top-level gravity byte on the portal rules") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto* selected = *BundleRegistry::select_for_simulation(version);
        const auto& tables = *protocol::ContentTables::for_protocol(selected->protocol);
        for (auto rules : {selected->rules->id, identity_rules, player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            const auto parse = [&](std::string_view body) {
                const std::array<std::string_view, 4> args{"2", "-60", "-4", body};
                return view::item_summon(bundle, tables, args);
            };
            const auto ordinary = parse(R"({Item:{id:"minecraft:stone"}})");
            require(ordinary && ordinary->command_summon && !ordinary->no_gravity, "omission keeps tag 63");
            const auto off = parse(R"({NoGravity:0b,Item:{id:"minecraft:stone"}})");
            const auto on = parse(R"({Item:{id:"minecraft:stone"},NoGravity:1b})");
            if (rules == portal_rules) {
                auto expected = *ordinary;
                expected.no_gravity = true;
                require(off == ordinary && on == expected, "explicit zero retains ordinary item bytes");
            } else {
                require(!off && !on, "do not reinterpret an old input, even with an explicit zero");
            }
            for (auto body : {R"({Item:{id:"minecraft:stone",NoGravity:1b}})", R"({NoGravity:1b})",
                              R"({NoGravity:0b,Item:{id:"minecraft:stone"},NoGravity:0b})",
                              R"({NoGravity:1b,Item:{id:"minecraft:stone"},NoGravity:1b})",
                              R"({NoGravity:1,Item:{id:"minecraft:stone"}})", R"({NoGravity:2b,Item:{id:"minecraft:stone"}})",
                              R"({NoGravity:01b,Item:{id:"minecraft:stone"}})", R"({NoGravity:"1b",Item:{id:"minecraft:stone"}})",
                              R"({NoGravity:1bjunk,Item:{id:"minecraft:stone"}})", R"({NoGravity:,Item:{id:"minecraft:stone"}})"})
                require(!parse(body), body);
        }
    }
}

CIRCUIT_TEST("operator item summon uses player history and preserves provenance through restoration") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) for (bool enabled : {false, true}) {
            Host h(version, rules, nullptr, 1, enabled);
            h.join();
            h.tick();
            const auto before = h.engine->dump().next_entity_id;
            h.command(R"(summon minecraft:item 5 6 9 {Item:{id:"minecraft:stone",count:1},PickupDelay:10000})");
            h.tick();
            const auto saved = h.engine->dump();
            const auto& entries = saved.overworld().entities;
            if (!enabled || rules != player_rules) {
                require(entries.empty() && saved.next_entity_id == before, "no creation on disabled paths");
                continue;
            }
            require(entries.size() == 1 && entries.front().command_summoned_item(), "one command item");
            const auto& e = entries.front();
            require(e.uuid != entity::Uuid{} && e.position == Vec3{5.5, 5.96, 9.5} && e.velocity == Vec3{0, -0.0392, 0},
                    "first active movement");
            const bool legacy = h.bundle.protocol == 769;
            require(e.item().age == 1 && e.item().pickup_delay == 9999 && e.item().health == (legacy ? 0 : 5) &&
                    e.item().fire == (legacy ? -1 : 0), "release-specific dry counters");
            Host reopened(version, rules, &saved, 1, enabled);
            require(reopened.engine->dump().overworld().entities == entries, "restore identity, position and origin");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
