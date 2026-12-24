// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include "../../src/server/item_argument.hpp"
#include <algorithm>
#include <cmath>

namespace circuit::test::avatar {
namespace {
using gameplay::EntityKind;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};

Bytes displacement(const Host& h, int number, Vec3 from, Vec3 to) {
    const auto difference = [](double a, double b) {
        return static_cast<std::int16_t>(std::floor(b * 4096. + .5) - std::floor(a * 4096. + .5));
    };
    return protocol::Writer{}.varint(h.packet("move_entity_pos")).varint(number)
        .i16(difference(from.x, to.x)).i16(difference(from.y, to.y)).i16(difference(from.z, to.z)).boolean(false).take();
}

BlockState rod(const Host& h, std::string_view facing) {
    const auto type = registry::find_block(h.bundle.schema.content_release, "lightning_rod").value();
    const std::array properties{registry::Property{"facing", std::string(facing)}, registry::Property{"powered", "false"},
                                registry::Property{"waterlogged", "false"}};
    return BlockState::registered(registry::state_of(type, properties).value());
}

CIRCUIT_TEST("lightning summon isolates dimensions, publishes one bolt and retires it once") {
    for (const auto version : releases) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.queue.admit(ticket(903, {}, 0), DimensionId::the_nether).value();
        h.queue.admit(ticket(904, {}, 0), DimensionId::the_end).value();
        h.tick({SetGameRule{"doFireTick", 0}});
        h.tick();
        h.selected({});
        for (auto invalid : {"summon lightning_bolt 1 2", "summon lightning_bolt 0 -140000 0",
                             "summon lightning_bolt 100000 1 0", "summon lightning_bolt 1 1 1 {Fire:2s}",
                             "execute in nowhere run summon lightning_bolt 1 1 1",
                             "execute in the_end run summon minecraft:lightning_bolt ~ -140000 ~"})
            h.command(invalid);
        h.tick();
        const auto empty = h.engine->dump();
        for (const auto dim : {level, DimensionId::the_nether, DimensionId::the_end})
            require(empty.level(dim).entities.empty(), "bad summon leaves all dimensions empty");
        const int add = h.packet("add_entity"), move = h.packet("move_entity_pos"), motion = h.packet("set_entity_motion");
        const int remove = h.packet("remove_entities");
        require(h.selected({add}).empty(), "no rejected flash");
        h.command("summon minecraft:lightning_bolt 1.25 1 6.5 {}");
        h.command("execute in the_nether run summon lightning_bolt ~ 64 ~");
        h.command("execute in the_end run summon lightning_bolt ~ 32 ~");
        h.tick();
        const auto state = h.engine->dump();
        for (const auto dim : {level, DimensionId::the_nether, DimensionId::the_end}) {
            const auto& list = state.level(dim).entities;
            require(list.size() == 1 && list[0].kind == EntityKind::lightning_bolt, "one bolt in each world");
        }
        constexpr Vec3 origin{1.25, 1., 6.5};
        const auto& body = state.overworld().entities.front();
        require(body.position == origin && state.level(DimensionId::the_nether).entities.front().position == Vec3{.0625, 64., .0625} &&
                state.level(DimensionId::the_end).entities.front().position == Vec3{.5, 32., .5}, "position in the selected world");
        const auto seen = h.selected({add, move, motion, remove});
        const bool early = h.bundle.protocol == 769;
        require(seen.size() == (early ? 3u : 2u), "only the local appearance");
        const int id = protocol::open_packet(seen.front())->fields.varint().value();
        require(seen.front() == h.wire.spawn_entity(id, {body.uuid.high, body.uuid.low}, early ? 74 : 75, origin,
                                                    0.f, 0.f, 0.f, 0, {}) &&
                (!early || seen[1] == h.wire.entity_motion(id, {})) && seen.back() == displacement(h, id, origin, origin),
                "stationary initial bundle and first move");
        for (int turn = 0; turn < 40; ++turn) h.tick();
        require(h.selected({add, move, motion, remove}) == std::vector<Bytes>{h.wire.remove_entities({id})},
                "repeat flashes reuse the original identifier");
    }
}

CIRCUIT_TEST("lightning has no entity attacker and shares the death translation with chat") {
    for (const auto version : releases) {
        Host seed(version, portal_rules);
        seed.tick({ticket(7, {}, 1), SetGameRule{"doFireTick", 0}, place({0, -1, 0}, blocks::stone())});
        auto state = seed.engine->dump();
        auto& inv = state.players.emplace_back();
        inv.player = player;
        auto& avatar = inv.avatar.emplace();
        avatar.position = spawn;
        avatar.living.health = 1;
        avatar.game_mode = 0;
        Host h(version, portal_rules, &state, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        h.selected({});
        const auto number = h.sessions.find(h.id)->number;
        h.tick({SummonEntity{"minecraft:lightning_bolt", spawn, {}}});
        const auto packets = h.selected({h.packet("damage_event"), h.packet("player_combat_kill"), h.packet("system_chat")});
        require(std::ranges::count(packets, h.wire.damage_event(number, 25)) == 1, "one direct lightning wound");
        require(std::ranges::count_if(packets, [](const auto& packet) {
            constexpr std::string_view key = "death.attack.lightningBolt";
            return std::ranges::search(packet, std::as_bytes(std::span(key))).begin() != packet.end();
        }) == 2, "lightning death screen and broadcast");
    }
}

CIRCUIT_TEST("lightning sparks distinguish rod axes from copper and precede a delayed creature fire flag") {
    for (auto version : releases) for (bool stepping : {false, true}) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({SetGameRule{"doFireTick", 0}, SetGameRule{"randomTickSpeed", 0}});
        const auto block = registry::find_block(h.bundle.schema.content_release, "oxidized_copper").value();
        const auto copper = BlockState::registered(registry::block(block).default_state);
        std::vector<CommandBody> setup;
        for (int x = 1; x <= 3; ++x) for (int z = 5; z <= 7; ++z)
            setup.emplace_back(place({x, 0, z}, copper));
        setup.emplace_back(place({2, 1, 6}, rod(h, "up")));
        setup.emplace_back(place({7, 1, 6}, rod(h, "east")));
        setup.emplace_back(place({11, 1, 6}, rod(h, "north")));
        setup.emplace_back(place({0, -1, 6}, blocks::stone()));
        h.tick(std::move(setup));
        h.selected({});
        h.tick({SpawnAnimal{AnimalSpecies::cow, {.5, 0, 6.5}}});
        const auto born = h.selected({h.packet("add_entity")});
        require(born.size() == 1, "one stationary target");
        const int cow = protocol::open_packet(born.front())->fields.varint().value();
        const auto step = [&] {
            if (stepping) h.sessions.ticking({20, true, 1}, view::Sessions::TickNotice::none, h.out);
            h.tick();
        };
        for (const auto x : {2., 7., 11.})
            h.queue.admit(SummonEntity{"minecraft:lightning_bolt", {x + .5, 2., 6.5}, {}}).value();
        step();
        const int data = h.packet("set_entity_data");
        const auto packets = h.selected({h.packet("damage_event"), h.packet("level_event"), data});
        const auto up = h.wire.level_event(3002, {2, 1, 6}, 1);
        const auto damage = h.wire.damage_event(cow, 25);
        const auto wound = protocol::Writer{}.varint(data).varint(cow).u8(9).varint(3).f32(5.f).u8(255).take();
        const auto fire = protocol::Writer{}.varint(data).varint(cow).u8(0).varint(0).u8(1).u8(255).take();
        const auto axis = std::ranges::find(packets, up);
        const auto hit = std::ranges::find(packets, damage);
        const auto health = std::ranges::find(packets, wound);
        // An environmental wound is a periodic update. A single frozen
        // step drains the health frame that normal play sends next turn.
        require(axis < hit && hit < health && (health != packets.end()) == stepping,
                "rod discharge, injury and health");
        require(std::ranges::count(packets, up) == 1 &&
                std::ranges::count(packets, h.wire.level_event(3002, {7, 1, 6}, 0)) == 1 &&
                std::ranges::count(packets, h.wire.level_event(3002, {11, 1, 6}, 2)) == 1, "three rod axes");
        std::vector<Bytes> expected;
        for (const auto& e : h.engine->events()) {
            if (e.kind != TraceKind::lightning_sparks) continue;
            expected.push_back(h.wire.level_event(3002, {e.pos.x, e.pos.y, e.pos.z}, e.a == 3 ? -1 : static_cast<int>(e.a)));
        }
        std::vector<Bytes> sparks;
        for (const auto& frame : packets)
            if (protocol::open_packet(frame)->id == h.packet("level_event")) sparks.push_back(frame);
        require(expected.size() > 3 && sparks == expected, "axis-free copper sparks keep traversal order");
        require(std::ranges::count(packets, fire) == 0, "no early flame metadata");
        step();
        const auto follow = h.selected({data, h.packet("level_event"), h.packet("damage_event")});
        require(std::ranges::count(follow, wound) == (stepping ? 0 : 1), "one health update per wound");
        require(std::ranges::count(follow, fire) == (h.bundle.protocol == 769 ? 1 : 0) &&
                std::ranges::count(follow, damage) == 0 && std::ranges::count(follow, up) == 0,
                "second pulse observes the damage cooldown and the release-specific fire clock");
    }
}

CIRCUIT_TEST("lightning from Channeling shows the rod contact before the delayed sparks") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const bool early = bundle.protocol == 769;
        const auto jar = official_jar(early ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Host seed(version, portal_rules);
        seed.tick({ticket(7, {}, 1), SetGameRule{"doFireTick", 0}, SetGameRule{"doWeatherCycle", 0}});
        const auto target = rod(seed, "up");
        seed.tick({place({0, -1, 4}, blocks::stone()), place({0, 0, 4}, target)});
        require(seed.engine->block(level, {0, 0, 4}) == target, "the rod is loaded before the throw");
        const auto weapon = server::item_argument("trident[enchantments={channeling:1}]",
            *protocol::ContentTables::for_protocol(bundle.protocol), seed.wire.components(),
            server::component_context(bundle, data->registries));
        require(weapon.has_value(), "Channeling on a trident");
        for (bool storm : {false, true}) {
            auto state = seed.engine->dump();
            state.weather.raining = true;
            state.weather.thundering = storm;
            state.weather.rain_time = state.weather.thunder_time = 600;
            state.weather.rain_level = 1.f;
            state.weather.thunder_level = storm ? 1.f : 0.f;
            auto& e = state.level(level).entities.emplace_back(EntityKind::trident);
            e.assign_spawn_id({state.next_entity_id++});
            e.uuid = {97, 13};
            e.seeded = true;
            e.own_random = 19;
            e.position = {.5078125, .65, 2.};
            e.velocity = {0., 0., 1.5};
            auto& spear = e.trident();
            spear.owner = player;
            spear.projectile = weapon->stack;
            spear.launched = spear.left_owner = true;
            spear.pickup = 1;
            spear.fire = early ? -1 : 0;
            Host h(version, portal_rules, &state, 0, false, data, false, 2, false, engine_under_test());
            h.join();
            h.tick();
            h.selected({});
            h.tick();
            const int added = h.packet("add_entity"), sound = h.packet("sound"), move = h.packet("move_entity_pos");
            const int motion = h.packet("set_entity_motion"), effect = h.packet("level_event");
            const auto frames = h.selected({added, sound, move, motion, effect});
            const int shift = early ? 0 : 41;
            const auto ground = std::ranges::find_if(frames, [&](const auto& packet) {
                auto read = protocol::open_packet(packet).value();
                return read.id == sound && read.fields.varint() == 1426 + shift;
            });
            require(ground != frames.end(), "rod contact sound");
            const auto arrival = std::ranges::find_if(frames, [&](const auto& frame) {
                return protocol::open_packet(frame)->id == added;
            });
            const auto thunder = std::ranges::find_if(frames, [&](const auto& packet) {
                auto read = protocol::open_packet(packet).value();
                return read.id == sound && read.fields.varint() == 1432 + shift;
            });
            if (!storm) {
                require(arrival == frames.end() && thunder == frames.end(), "ordinary rain does not channel");
                continue;
            }
            require(arrival < thunder && thunder < ground, "spawn, thunder and impact");
            const auto bolt = h.engine->entity(level, {2});
            require(bolt && bolt->kind == EntityKind::lightning_bolt && bolt->position.z == 4.375,
                    "the strike stays at the north face");
            const auto id = protocol::open_packet(*arrival)->fields.varint().value();
            const auto shifted = std::ranges::find(frames, displacement(h, id, {.5, 0., 4.5}, bolt->position));
            require(*arrival == h.wire.spawn_entity(id, {bolt->uuid.high, bolt->uuid.low}, early ? 74 : 75,
                    {.5, 0., 4.5}, 0, bolt->lightning().yaw, 0, 0, {}) && ground < shifted && shifted != frames.end(),
                    "cell-centered appearance followed by exact contact");
            require(std::ranges::count(frames, h.wire.entity_motion(id, {})) == (early ? 1 : 0),
                    "one extra motion packet only on protocol 769");
            auto in = protocol::open_packet(*thunder)->fields;
            require(in.varint() == 1432 + shift && in.varint() == 6 && in.i32() == 4 &&
                    in.i32() == static_cast<int>(8 * bolt->position.y) && in.i32() == 35 &&
                    in.f32() == 5.f && in.f32() == 1.f, "thunder at the precise contact in eighths");
            const auto up = h.wire.level_event(3002, {0, 0, 4}, 1);
            require(std::ranges::count(frames, up) == 0, "no discharge inside the spawning step");
            h.tick();
            require(std::ranges::count(h.selected({effect}), up) == 1, "one rod discharge on the first bolt step");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
