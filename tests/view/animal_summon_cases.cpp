// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/animal_summon.hpp"
#include <format>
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
            require(c.dimension == level && contracts::get_if<SpawnAnimal>(&c.body) &&
                    contracts::get<SpawnAnimal>(c.body) == expected[i], "species, centered block coordinates and signed timers");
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
        for (auto pos : {"NaN 0 2", "1e3 0 2", "1.2.3 0 2", "~x 0 2", "0 -65 2", "0 320 2", "30000000 0 2", "4096 0 2"})
            reject(std::string("summon cow ") + pos + " {" + std::string(stationary) + "}");
        // Local commands read relative coordinates from the sender.
        h.command("summon cow ~2 0 2 {" + std::string(stationary) + "}");
        h.sessions.process(h.network, h.out, *h.engine);
        const auto queued = h.queue.drain();
        const auto feet = h.engine->player(player)->avatar->position;
        require(queued.size() == 1 && contracts::get<SpawnAnimal>(queued.front().body).position == Vec3{feet.x + 2, 0, 2.5},
                "a relative column");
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
                            ",NoAI:0b", ",PersistenceRequired:1b", ",NoGravity:1b", R"(,variant:"minecraft:unknown")",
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
        for (auto start : {"chicken 4 0 4", "sheep 4 0 4", "cow 4096 0 4", "cow 4 -131137 4"})
            reject(std::string("summon ") + start + " {" + std::string(controlled) + "}");
        reject("summon cow 4 0 4 {NoGravity:1b,PersistenceRequired:1b,NoAI:0b}");
        reject(R"(summon cow 4 0 4 {NoAI:0b,NoGravity:1b,attributes:[{id:"minecraft:movement_speed",base:0d}]})");
        reject(R"(summon cow 4 0 4 {NoAI:0b,PersistenceRequired:1b,attributes:[{id:"minecraft:movement_speed",base:0d}]})");
    }
}

constexpr std::string_view walking = "NoAI:0b,NoGravity:0b,PersistenceRequired:1b";

CIRCUIT_TEST("a walking adult requires explicit gravity and AI without any speed override") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto parse = [&](std::string_view text) {
            const std::array<std::string_view, 4> args{"-1", "-60", "2.25", text};
            return view::animal_summon(bundle, AnimalSpecies::cow, args);
        };
        SpawnAnimal expected{.species = AnimalSpecies::cow, .position = {-0.5, -60, 2.25}, .mobile_cow = true};
        require(parse("{" + std::string(walking) + "}") == expected, "no positive timers");
        expected.in_love = 600;
        require(parse("{ NoGravity: 0b, InLove:600, Age:0, PersistenceRequired:1b, ForcedAge:0, NoAI:0b }") ==
                expected, "unordered observations with an explicit zero");
        expected.in_love = 0;
        expected.age = 10;
        require(parse("{" + std::string(walking) + ",Age:10}") == expected, "adult cool down");
        const auto variant = parse("{" + std::string(walking) + R"(,Age:10,variant:"minecraft:temperate"})");
        require(bundle.protocol == 772 ? variant == expected : !variant, "the explicit default is version-specific");
        for (auto tail : {",NoAI:0b", ",NoGravity:0b", ",NoGravity:1b", ",PersistenceRequired:1b", ",age:0",
                          ",InLove:-1", ",Age:-1", ",Age:1,InLove:1", ",Age:0,Age:0", ",InLove:0,InLove:0",
                          ",ForcedAge:0,ForcedAge:0", ",ForcedAge:0b", ",ForcedAge:1", ",Age:2147483648",
                          ",Motion:[0d,0d,0d]", ",Tags:[]", ",attributes:[]", ",EggLayTime:5",
                          R"(,attributes:[{id:"minecraft:movement_speed",base:0d}])", ",", "} extra"}) {
            require(!parse("{" + std::string(walking) + tail + "}"), tail);
        }
        for (auto malformed : {"{PersistenceRequired:1b}", "{NoAI:0b,PersistenceRequired:1b}",
                               "{NoGravity:0b,PersistenceRequired:1b}", "{NoGravity:0b,NoAI:0b}",
                               "{NoAI:1b,NoGravity:0b,PersistenceRequired:1b}",
                               "{NoAI:0b,NoGravity:0b,PersistenceRequired:0b}",
                               "{NoAI:0b,Nogravity:0b,PersistenceRequired:1b}",
                               "{noai:0b,NoGravity:0b,PersistenceRequired:1b}",
                               "{NoAI:1b,NoGravity:1b,PersistenceRequired:1b,ForcedAge:0}"})
            require(!parse(malformed), malformed);
        for (auto name : {AnimalSpecies::chicken, AnimalSpecies::sheep}) {
            const std::array<std::string_view, 4> args{"1", "0", "3", "{NoAI:0b,NoGravity:0b,PersistenceRequired:1b}"};
            require(!view::animal_summon(bundle, name, args), "other species need their own profile fields");
        }
    }
}

CIRCUIT_TEST("a walking summon enters the current authorized history once without altering legacy inputs") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto submit = [&](std::string_view rules, bool allow, view::ChunkProjection layout) {
            Host h(version, rules, nullptr, 1, allow, {}, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), layout);
            h.join();
            h.tick();
            const auto next = h.queue.next_admission();
            h.command("summon minecraft:cow 4 0 4 {" + std::string(walking) + ", InLove:600}");
            h.sessions.process(h.network, h.out, *h.engine);
            const TickInput input{2, h.queue.drain()};
            if (!allow || rules != portal_rules || layout != view::ChunkProjection::current) {
                require(input.commands.empty() && h.queue.next_admission() == next, "no allocation");
                return;
            }
            const SpawnAnimal cow{.species = AnimalSpecies::cow, .position = {4.5, 0, 4.5},
                                  .in_love = 600, .mobile_cow = true};
            require(input.commands == std::vector<Command>{{next, cow, level}} &&
                    h.queue.next_admission() == next + 1, "exact typed admission");
            const ReplayLog log{version, std::string(portal_rules), 7, {input}, std::string(h.bundle.rules->block_registry)};
            require(check_replay_rules(log, h.bundle) && decode_replay(encode_replay(log).value()) == log,
                    "round trip through the v15 command codec");
        };
        submit(portal_rules, true, view::ChunkProjection::current);
        submit(portal_rules, true, view::ChunkProjection::first_generation);
        submit(player_rules, true, view::ChunkProjection::current);
        submit(portal_rules, false, view::ChunkProjection::current);
    }
}

CIRCUIT_TEST("a malformed cow notifies only its sender and the change of the floor refuses no cow") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        auto bob = h.network.connect(h.bundle.protocol);
        h.network.admit({bob, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::size_t read{};
        const std::vector<int> types{h.packet("system_chat"), h.packet("add_entity"), h.packet("container_set_content")};
        h.selected(types);
        h.selected(bob->id(), read, types);
        const auto saved = h.engine->dump().next_entity_id;
        const auto reply = [&](std::string key) {
            auto error = protocol::nbt::Tag::compound();
            error.set("translate", protocol::nbt::Tag::string(std::move(key)));
            auto extra = protocol::nbt::Tag::list(protocol::nbt::TagType::compound);
            extra.push(std::move(error));
            auto line = protocol::nbt::colored_text("", "red");
            line.set("extra", std::move(extra));
            return h.wire.system_chat(line);
        };
        const auto next = h.queue.next_admission();
        h.command("summon cow 4 0 4 {" + std::string(walking) + ",NoGravity:0b}");
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.next_admission() == next, "duplicate not admitted");
        h.out.flush();
        require(h.selected(types) == std::vector<Bytes>{reply("command.unknown.argument")}, "syntax feedback");
        const auto suffix = "summon minecraft:cow 9 -60 9 {" + std::string(walking) +
                            ",Age:0,ForcedAge:0,InLove:600} extra";
        h.command("summon minecraft:cow 30000001 -60 8.5 {" + std::string(walking) + "}");
        h.command(suffix);
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto denied = h.selected(types);
        require(denied.size() == 3 && denied[0] == reply("commands.summon.invalidPosition") &&
                denied[1] == reply("command.unknown.argument") && h.queue.next_admission() == next,
                "out of bounds and trailing input have separate diagnostics");
        protocol::Reader reader(denied.back());
        require(reader.varint() == h.packet("system_chat"), "additional context");
        const auto line = protocol::nbt::read_network(reader).value();
        const auto& context = line.find("extra")->items().at(0);
        const auto* click = context.find(h.bundle.protocol == 772 ? "click_event" : "clickEvent");
        require(click && click->find(h.bundle.protocol == 772 ? "command" : "value")->text() == "/" + suffix,
                "versioned suggestion");
        const auto& parts = context.find("extra")->items();
        require(parts.size() == 4 && parts[1].find("")->text() == "Love:600} " &&
                parts[2].find("text")->text() == "extra" &&
                parts[3].find("translate")->text() == "command.context.here", "cursor starts at the trailing argument");
        h.queue.admit(place({4, -1, 4}, blocks::air()), level).value();
        h.command("summon cow 4 0 4 {" + std::string(walking) + "}");
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.next_admission() == next + 2, "queued after the change to the floor");
        h.tick();
        const std::vector<int> chat{h.packet("system_chat")};
        const auto placed = h.selected(chat);
        require(placed.size() == 1, std::format("{} answers", placed.size()));
        require(placed.front() != reply("commands.summon.failed"), "placed over a hole as well");
        require(h.selected(bob->id(), read, chat).empty(), "no answer for the other player");
        const auto next_id = h.engine->dump().next_entity_id;
        require(next_id == saved + 1, std::format("id {} after {}", next_id, saved));
    }
}

CIRCUIT_TEST("two walking summons accept wheat by network number and produce one visible calf") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.command("summon cow 0 0 2 {" + std::string(walking) + "}");
        h.command("summon cow 2 0 2 {" + std::string(walking) + "}");
        h.tick({SetPlayerSlot{player, 36, {items::wheat, 2}}, SetGameRule{"doMobLoot", 0}});
        const auto adds = h.selected({h.packet("add_entity")});
        require(adds.size() == 2, "two adults");
        for (const auto& packet : adds) {
            const auto id = protocol::open_packet(packet)->fields.varint().value();
            h.input(h.play("interact").varint(id).varint(0).varint(0).boolean(false).take());
        }
        h.tick();
        require(h.engine->player(player)->slots[36].empty() && h.selected({h.packet("entity_event")}).size() == 2,
                "the player used both portions");
        for (int i = 0; i < 64; ++i) h.tick();
        const auto saved = h.engine->dump();
        const auto& family = saved.overworld().entities;
        require(family.size() == 3 && family[0].animal().activity.origin == animal::CowOrigin::mobile &&
                family[1].animal().activity.origin == animal::CowOrigin::mobile &&
                family[2].animal().activity.origin == animal::CowOrigin::born &&
                family[0].animal().timers.age > 0 && family[1].animal().timers.age > 0 &&
                family[2].animal().timers.age < 0 && family[0].position.x > 0.5 && family[1].position.x < 2.5 &&
                h.selected({h.packet("add_entity")}).size() == 1, "approach, cool down and publish one calf");
        Host restored(version, portal_rules, &saved);
        require(restored.engine->dump().overworld().entities == family, "identities and activity restored");
    }
}

CIRCUIT_TEST("controlled sheep and chickens require an explicit supported adult profile") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (auto species : {AnimalSpecies::sheep, AnimalSpecies::chicken}) {
            const bool bird = species == AnimalSpecies::chicken;
            const auto parse = [&](std::string_view fields) {
                const std::array<std::string_view, 4> args{"4", "0", "4", fields};
                return view::animal_summon(bundle, species, args);
            };
            const std::string suffix = bird ? ",EggLayTime:6800" : ",Sheared:0b,Color:0b";
            const auto start = "{" + std::string(controlled);
            const auto body = start + suffix;
            SpawnAnimal expected{.species = species, .position = {4.5, 0, 4.5}, .controlled_livestock = true};
            if (bird) expected.egg_lay_time = 6800;
            require(parse(body + "}") == expected, "zero speed adult");
            require(parse(body + ",ForcedAge:0,InLove:0,Age:0}") == expected, "signed zero counters");
            const auto temperate = parse(body + R"(,variant:"minecraft:temperate"})");
            require(bird && bundle.protocol == 772 ? temperate == expected : !temperate, "variant scope");
            require(!parse(start + "}") && !parse(body + suffix + "}"), "missing or repeated profile data");
            require(!parse(start + ",Color:0b}") && !parse(start + ",Sheared:0b}"), "partial fleece");
            for (auto tail : {",NoAI:0b", ",NoGravity:1b", ",Age:-1", ",InLove:-1", ",Age:1,InLove:1",
                              ",EggLayTime:1", ",Sheared:1b", ",Color:2b", ",ForcedAge:1", ",age:0",
                              R"(,attributes:[{id:"minecraft:movement_speed",base:0d}])"}) {
                require(!parse(body + tail + "}"), tail);
            }
            const std::string attributes = R"(,PersistenceRequired:1b,attributes:[{id:"minecraft:movement_speed",base:0d}])";
            for (auto flags : {"{NoGravity:1b", "{NoGravity:0b,NoAI:0b", "{NoGravity:1b,NoAI:1b"})
                require(!parse(flags + attributes + suffix + "}"), flags);
        }
    }
}

CIRCUIT_TEST("a walking flock needs normal gravity and a complete adult profile without a speed override") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (auto species : {AnimalSpecies::sheep, AnimalSpecies::chicken}) {
            const auto parse = [&](std::string_view text) {
                const std::array<std::string_view, 4> args{"4", "0", "4", text};
                return view::animal_summon(bundle, species, args);
            };
            const bool bird = species == AnimalSpecies::chicken;
            const std::string fields = bird ? ",EggLayTime:6800" : ",Color:0b,Sheared:0b";
            const auto start = "{" + std::string(walking);
            const auto animal = start + fields;
            SpawnAnimal expected{.species = species, .position = {4.5, 0, 4.5}, .mobile_livestock = true};
            if (bird) expected.egg_lay_time = 6800;
            require(parse(animal + "}") == expected, "normal movement profile");
            const auto temperate = parse(animal + R"(,variant:"minecraft:temperate"})");
            require(bird && bundle.protocol == 772 ? temperate == expected : !temperate, "variant boundary");
            expected.in_love = 600;
            require(parse("{PersistenceRequired:1b,Age:0,ForcedAge:0,InLove:600,NoGravity:0b,NoAI:0b" + fields + "}") ==
                    expected, "both measured profiles preserve input timers");
            require(!parse(start + "}") && !parse(animal + fields + "}") &&
                    !parse(start + ",Color:0b}") && !parse(start + ",Sheared:0b}"), "missing and duplicate fields");
            for (auto tail : {",NoAI:0b", ",NoGravity:1b", ",PersistenceRequired:1b", ",InLove:-1",
                              ",Age:-1", ",Age:1,InLove:1", ",Age:0,Age:0", ",ForcedAge:1", ",EggLayTime:1",
                              ",Color:3b", ",Sheared:1b", R"(,variant:"minecraft:unknown")",
                              R"(,attributes:[{id:"minecraft:movement_speed",base:0d}])"})
                require(!parse(animal + tail + "}"), tail);
            for (auto flags : {"{NoAI:0b,PersistenceRequired:1b", "{NoGravity:0b,PersistenceRequired:1b",
                               "{NoAI:1b,NoGravity:0b,PersistenceRequired:1b", "{NoAI:0b,NoGravity:0b"})
                require(!parse(flags + fields + "}"), flags);
        }
    }
}

CIRCUIT_TEST("a summoned walking flock needs no floor and survives a restart") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.selected({});
        const auto next = h.engine->dump().next_entity_id;
        h.queue.admit(place({4, -1, 4}, blocks::air()), level).value();
        h.command("summon sheep 4 0 4 {" + std::string(walking) + ",Color:0b,Sheared:0b}");
        h.command("summon chicken 6 0 4 {" + std::string(walking) + ",EggLayTime:6800}");
        h.tick();
        const auto save = h.engine->dump();
        const auto& flock = save.overworld().entities;
        require(flock.size() == 2 && flock[0].kind == EntityKind::sheep && flock[0].id.value == next &&
                flock[1].kind == EntityKind::chicken && flock[1].id.value == next + 1 &&
                flock[1].animal().activity.origin == animal::BreedOrigin::walking_flock &&
                flock[1].animal().timers.egg_lay_time.has_value(), "ids follow the order of the commands");
        const auto messages = h.selected({h.packet("system_chat")});
        const auto has = [&](const Bytes& frame, std::string_view key) {
            return std::string_view(reinterpret_cast<const char*>(frame.data()), frame.size()).contains(key);
        };
        require(messages.size() == 2 && has(messages[0], "commands.summon.success") &&
                has(messages[0], "entity.minecraft.sheep") && has(messages[1], "commands.summon.success") &&
                has(messages[1], "entity.minecraft.chicken"), "both are confirmed in order");
        Host restored(version, portal_rules, &save);
        require(restored.engine->dump().overworld().entities == flock, "walking state and timers survive recovery");
    }
}

CIRCUIT_TEST("only authorized current v15 commands admit a flock, in original order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto submit = [&](std::string_view rules, bool allow, view::ChunkProjection layout) {
            Host h(version, rules, nullptr, 1, allow, {}, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), layout);
            h.join();
            h.tick();
            const auto next = h.queue.next_admission();
            h.command("summon minecraft:sheep 4 0 4 {" + std::string(controlled) + ",Color:0b,Sheared:0b,InLove:360}");
            h.command("summon chicken 6 0 4 {" + std::string(controlled) + ",EggLayTime:6800,Age:20}");
            h.command("summon minecraft:sheep 4 0 6 {" + std::string(walking) + ",Color:0b,Sheared:0b,Age:20}");
            h.command("summon chicken 6 0 6 {" + std::string(walking) + ",InLove:600,EggLayTime:6800}");
            h.sessions.process(h.network, h.out, *h.engine);
            const TickInput input{2, h.queue.drain()};
            if (!allow || rules != portal_rules || layout != view::ChunkProjection::current) {
                require(input.commands.empty() && h.queue.next_admission() == next, "no history");
                return;
            }
            const SpawnAnimal sheep{.species = AnimalSpecies::sheep, .position = {4.5, 0, 4.5},
                                    .in_love = 360, .controlled_livestock = true};
            const SpawnAnimal hen{.species = AnimalSpecies::chicken, .position = {6.5, 0, 4.5},
                                  .age = 20, .egg_lay_time = 6800, .controlled_livestock = true};
            const SpawnAnimal ewe{.species = AnimalSpecies::sheep, .position = {4.5, 0, 6.5},
                                  .age = 20, .mobile_livestock = true};
            const SpawnAnimal bird{.species = AnimalSpecies::chicken, .position = {6.5, 0, 6.5},
                                   .in_love = 600, .egg_lay_time = 6800, .mobile_livestock = true};
            require(input.commands == std::vector<Command>{{next, sheep, level}, {next + 1, hen, level},
                                                          {next + 2, ewe, level}, {next + 3, bird, level}} &&
                    h.queue.next_admission() == next + 4, "controlled and walking adults keep separate histories");
            const ReplayLog log{version, std::string(portal_rules), 7, {input}, std::string(h.bundle.rules->block_registry)};
            require(check_replay_rules(log, h.bundle) && decode_replay(encode_replay(log).value()) == log,
                    "command provenance survives a replay");
        };
        submit(portal_rules, true, view::ChunkProjection::current);
        submit(portal_rules, true, view::ChunkProjection::first_generation);
        submit(player_rules, true, view::ChunkProjection::current);
        submit(portal_rules, false, view::ChunkProjection::current);
    }
}

CIRCUIT_TEST("flock parents accept food by network number and produce one visible young animal") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool bird : {false, true}) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        const std::string name = bird ? "chicken" : "sheep";
        const std::string fields = bird ? ",EggLayTime:6800}" : ",Color:0b,Sheared:0b}";
        for (auto x : {"0", "2"})
            h.command("summon " + name + " " + x + " 0 2 {" + std::string(controlled) + fields);
        const auto food = bird ? items::wheat_seeds : items::wheat;
        h.tick({SetPlayerSlot{player, 36, {food, 2}}, SetGameRule{"doMobLoot", 0}});
        const auto adds = h.selected({h.packet("add_entity")});
        require(adds.size() == 2, "two parents");
        for (const auto& packet : adds) {
            const auto id = protocol::open_packet(packet)->fields.varint().value();
            h.input(h.play("interact").varint(id).varint(0).varint(0).boolean(false).take());
        }
        h.tick();
        require(h.engine->player(player)->slots[36].empty() && h.selected({h.packet("entity_event")}).size() == 2,
                "one feeding per parent");
        for (int i = 0; i < 64; ++i) h.tick();
        const auto saved = h.engine->dump();
        const auto& family = saved.overworld().entities;
        require(family.size() == 3 && family[0].animal().timers.age > 0 && family[1].animal().timers.age > 0 &&
                family[2].kind == (bird ? EntityKind::chicken : EntityKind::sheep) &&
                family[2].animal().activity.origin == animal::BreedOrigin::born &&
                family[2].animal().timers.age < 0 && family[2].animal().timers.egg_lay_time.has_value() == bird &&
                h.selected({h.packet("add_entity")}).size() == 1, "one baby with its own timers");
        Host restored(version, portal_rules, &saved);
        require(restored.engine->dump().overworld().entities == family, "the same family after restore");
    }
}

CIRCUIT_TEST("temperate unsaddled pigs preserve all three movement profiles and version boundaries") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& older = **BundleRegistry::select_for_replay(version, player_rules);
        constexpr auto species = AnimalSpecies::pig;
        require(view::summon_species("pig") == species && view::summon_species("minecraft:pig") == species &&
                !view::summon_species("sample:pig"), "only the two supported names");
        for (auto body : {stationary, controlled, walking}) {
            const auto parse = [&](std::string_view suffix) {
                const auto data = "{" + std::string(body) + std::string(suffix) + "}";
                const std::array<std::string_view, 4> args{"4", "0", "4", data};
                require(!view::animal_summon(older, species, args), "no older record for pigs");
                return view::animal_summon(bundle, species, args);
            };
            const SpawnAnimal expected{.species = species, .position = {4.5, 0, 4.5},
                                       .controlled_livestock = body == controlled, .mobile_livestock = body == walking};
            require(parse("") == expected && parse(",ForcedAge:0") == expected, "unsaddled by default");
            const auto explicit_state = parse(",Saddle:0b");
            const auto variant = parse(R"(,variant:"minecraft:temperate")");
            require(bundle.protocol == 769 ? explicit_state == expected && !variant : !explicit_state && variant == expected,
                    "protocol-specific unsaddled and temperate fields");
            auto saddled = expected;
            saddled.pig.emplace().saddled = true;
            require(bundle.protocol == 769 ? parse(",Saddle:1b") == saddled : !parse(",Saddle:1b"),
                    "only the legacy pig stores its saddle as a byte");
            for (auto suffix : {",Saddle:0", ",Saddle:0b,Saddle:0b", ",EggLayTime:1",
                                ",Color:0b", ",Sheared:0b", ",ForcedAge:1", R"(,variant:"minecraft:unknown")",
                                R"(,variant:"minecraft:temperate",variant:"minecraft:temperate")",
                                R"(,Saddle:0b,variant:"minecraft:temperate")"})
                require(!parse(suffix), "unsupported pig field");
            if (body != stationary)
                require(!parse(",Age:-1") && !parse(",Age:20,InLove:5"), "adults with compatible timers");
        }
    }
}

CIRCUIT_TEST("pig commands require a current authorized v15 session even for a stationary pig") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto submit = [&](std::string_view rules, bool allow, view::ChunkProjection layout) {
            Host h(version, rules, nullptr, 1, allow, {}, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), layout);
            h.join();
            h.tick();
            const auto next = h.queue.next_admission();
            h.command("summon pig 4 0 4 {" + std::string(stationary) + ",Age:-20}");
            h.command("summon minecraft:pig 4 0 6 {" + std::string(controlled) + ",InLove:600}");
            const auto gear = h.bundle.protocol == 769 ? ",Saddle:1b}" :
                R"(,equipment:{saddle:{id:"minecraft:saddle",count:1}},drop_chances:{saddle:2.0f}})";
            h.command("summon pig 7 0 4 {" + std::string(walking) + gear);
            h.command("summon pig 6 0 4 {" + std::string(walking) + ",Saddle:2b}");
            h.command("summon pig 6 0 4 {" + std::string(walking) + ",Age:20}");
            h.sessions.process(h.network, h.out, *h.engine);
            const TickInput input{2, h.queue.drain()};
            if (!allow || rules != portal_rules || layout != view::ChunkProjection::current) {
                require(input.commands.empty() && next == h.queue.next_admission(), "no unauthorized history");
                return;
            }
            constexpr auto pig = AnimalSpecies::pig;
            const SpawnAnimal baby{.species = pig, .position = {4.5, 0, 4.5}, .age = -20};
            const SpawnAnimal fixed{.species = pig, .position = {4.5, 0, 6.5}, .in_love = 600, .controlled_livestock = true};
            const SpawnAnimal adult{.species = pig, .position = {6.5, 0, 4.5}, .age = 20, .mobile_livestock = true};
            SpawnAnimal ride{.species = pig, .position = {7.5, 0, 4.5}, .mobile_livestock = true};
            ride.pig.emplace().saddled = true;
            if (h.bundle.protocol == 772) ride.pig->drop = 2.f;
            require(input.commands == std::vector<Command>{{next, baby, level}, {next + 1, fixed, level},
                                                           {next + 2, ride, level}, {next + 3, adult, level}} &&
                    h.queue.next_admission() == next + 4, "no rejected pig or admission gap");
            const ReplayLog log{version, std::string(portal_rules), 7, {input}, std::string(h.bundle.rules->block_registry)};
            require(check_replay_rules(log, h.bundle) && decode_replay(encode_replay(log).value()) == log,
                    "stationary pigs also require the dedicated replay record");
        };
        submit(portal_rules, true, view::ChunkProjection::current);
        submit(portal_rules, true, view::ChunkProjection::first_generation);
        submit(player_rules, true, view::ChunkProjection::current);
        submit(portal_rules, false, view::ChunkProjection::current);
    }
}

CIRCUIT_TEST("sheep summon profiles preserve every wool color without widening the legacy grammar") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& current = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& legacy = **BundleRegistry::select_for_replay(version, player_rules);
        const auto parse = [](const VersionBundle& bundle, std::string_view body, std::string_view fields,
                              AnimalSpecies species = AnimalSpecies::sheep) {
            const auto data = "{" + std::string(body) + std::string(fields) + "}";
            const std::array<std::string_view, 4> args{"4", "0", "4", data};
            return view::animal_summon(bundle, species, args);
        };
        for (const auto body : {stationary, controlled, walking}) {
            for (std::uint8_t color = 0; color < 16; ++color) {
                const auto fields = ",Sheared:0b,Color:" + std::to_string(color) + "b";
                const SpawnAnimal expected{.species = AnimalSpecies::sheep, .position = {4.5, 0, 4.5},
                                           .controlled_livestock = body == controlled,
                                           .mobile_livestock = body == walking, .wool_color = color};
                require(parse(current, body, fields) == expected, "exact dye and movement profile");
                const auto old = parse(legacy, body, fields);
                require(body == stationary && color == 0 ? old == expected : !old, "legacy white sheep only");
            }
            for (auto bad : {"-1b", "-0b", "16b", "256b", "2147483648b", "00b", "03b", "3B", "3", "3s",
                             "1.0b", "+7b", "b", "3b,Color:3b", "3b,Color:0b", "3b,Sheared:0b"})
                require(!parse(current, body, std::string(",Sheared:0b,Color:") + bad), bad);
            require(!parse(current, body, ",Color:1b") && !parse(current, body, ",Color:1b,Sheared:1b"),
                    "a colored sheep must explicitly be unshorn");
            for (auto species : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::chicken}) {
                auto fields = species == AnimalSpecies::chicken ? ",EggLayTime:6800,Color:1b" : ",Color:1b";
                require(!parse(current, body, fields, species), "other animals do not accept wool color");
            }
        }
        for (const auto* bundle : {&current, &legacy}) {
            const auto white = parse(*bundle, stationary, "");
            require(white && white->wool_color == 0 && parse(*bundle, stationary, ",Color:0b") == white &&
                    parse(*bundle, stationary, ",Sheared:0b") == white, "stationary white defaults");
        }
    }
}

CIRCUIT_TEST("colored sheep commands need an authorized current v15 connection for every movement profile") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto submit = [&](std::string_view rules, bool allow, view::ChunkProjection layout) {
            Host h(version, rules, nullptr, 1, allow, {}, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), layout);
            h.join();
            h.tick();
            const auto next = h.queue.next_admission();
            h.command("summon sheep 4 0 4 {" + std::string(stationary) + ",Age:-20,Color:1b,Sheared:0b}");
            h.command("summon sheep 4 0 4 {" + std::string(stationary) + ",Color:16b,Sheared:0b}");
            h.command("summon minecraft:sheep 4 0 6 {" + std::string(controlled) + ",InLove:600,Sheared:0b,Color:14b}");
            h.command("summon sheep 6 0 4 {" + std::string(walking) + ",Color:3b,Sheared:1b}");
            h.command("summon sheep 6 0 4 {" + std::string(walking) + ",Color:15b,Sheared:0b,Age:20}");
            h.sessions.process(h.network, h.out, *h.engine);
            const TickInput input{2, h.queue.drain()};
            if (!allow || rules != portal_rules || layout != view::ChunkProjection::current) {
                require(input.commands.empty() && next == h.queue.next_admission(), "no colored sheep admitted");
                return;
            }
            constexpr auto sheep = AnimalSpecies::sheep;
            const SpawnAnimal baby{.species = sheep, .position = {4.5, 0, 4.5}, .age = -20, .wool_color = 1};
            const SpawnAnimal fixed{.species = sheep, .position = {4.5, 0, 6.5}, .in_love = 600,
                                    .controlled_livestock = true, .wool_color = 14};
            const SpawnAnimal adult{.species = sheep, .position = {6.5, 0, 4.5}, .age = 20,
                                    .mobile_livestock = true, .wool_color = 15};
            require(input.commands == std::vector<Command>{{next, baby, level}, {next + 1, fixed, level},
                                                           {next + 2, adult, level}} &&
                    h.queue.next_admission() == next + 3, "invalid fleece cannot spend an admission");
            const ReplayLog log{version, std::string(portal_rules), 7, {input}, std::string(h.bundle.rules->block_registry)};
            require(check_replay_rules(log, h.bundle) && decode_replay(encode_replay(log).value()) == log,
                    "all three colors and profiles survive replay");
        };
        submit(portal_rules, true, view::ChunkProjection::current);
        submit(portal_rules, true, view::ChunkProjection::first_generation);
        submit(player_rules, true, view::ChunkProjection::current);
        submit(portal_rules, false, view::ChunkProjection::current);
    }
}

CIRCUIT_TEST("farm animal variants accept one exact climate on the authorized 772 command path") {
    using enum AnimalSpecies;
    using enum AnimalVariant;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto exercise = [&](std::string_view rules, bool permitted, view::ChunkProjection layout) {
            Host h(version, rules, nullptr, 1, permitted, {}, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), layout);
            h.join();
            h.tick();
            auto next = h.queue.next_admission();
            std::vector<SpawnAnimal> accepted;
            for (auto species : {cow, pig, chicken}) for (auto variant : {warm, cold}) {
                const std::string name = species == cow ? "cow" : species == pig ? "pig" : "chicken";
                auto profile = std::string(stationary);
                if (species == chicken) profile += ",EggLayTime:8200";
                profile += variant == warm ? R"(,variant:"minecraft:warm")" : R"(,variant:"minecraft:cold")";
                const auto text = "summon " + name + " 4 0 4 {" + profile;
                h.command(text + "}");
                h.command(text + R"(,variant:"minecraft:temperate"})");
                if (!permitted) {
                    h.sessions.process(h.network, h.out, *h.engine);
                    require(!h.queue.size() && h.queue.next_admission() == next, "no permission, no command");
                    h.calm(2);
                    next = h.queue.next_admission();
                }
                SpawnAnimal expected{.species = species, .position = {4.5, 0, 4.5}, .variant = variant};
                if (species == chicken) expected.egg_lay_time = 8200;
                accepted.push_back(expected);
            }
            h.command(R"(summon sheep 4 0 4 {NoAI:1b,NoGravity:1b,PersistenceRequired:1b,variant:"minecraft:warm"})");
            h.sessions.process(h.network, h.out, *h.engine);
            if (h.bundle.protocol != 772 || !permitted || layout != view::ChunkProjection::current || rules != portal_rules) {
                require(!h.queue.size() && h.queue.next_admission() == next, "no unsupported variant command");
                return;
            }
            const TickInput tick{2, h.queue.drain()};
            require(tick.commands.size() == accepted.size(), "no sheep or duplicate climate fields");
            for (std::size_t i = 0; i < accepted.size(); ++i)
                require(tick.commands.at(i) == Command{next + i, accepted.at(i), level}, "climate in admission order");
            const ReplayLog log{version, std::string(rules), 7, {tick}, std::string(h.bundle.rules->block_registry)};
            require(check_replay_rules(log, h.bundle) && decode_replay(encode_replay(log).value()) == log,
                    "each explicit variant retains its exact input");
        };
        exercise(portal_rules, true, view::ChunkProjection::current);
        exercise(portal_rules, false, view::ChunkProjection::current);
        exercise(portal_rules, true, view::ChunkProjection::first_generation);
        exercise(player_rules, true, view::ChunkProjection::current);
    }
}
} // namespace
} // namespace circuit::test::avatar
