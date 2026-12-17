// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/gameplay/effects.hpp>

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("loopback block commands admit full boxes in order and reject invalid coordinates and excessive volume") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto& mapping = *evidence::ContentMapping::for_game_version(h.bundle.schema.content_release);
        const auto at = [&](int x) { return h.engine->block(level, {x, 0, 2}).value(); };
        const auto air = at(1);
        for (auto bad : {"fill 1 0 2 1 0 40000 stone", "fill 1 0 2 1 2049 2 stone",
                         "setblock 1oops 0 2 stone", "setblock 1 0 2 minecraft:missing",
                         "setblock 1 ~2147483647 2 stone", "setblock 1 0 2 stone extra"})
            h.command(bad);
        h.tick();
        require(at(1) == air, "no part of an invalid command changes the world");
        h.command("fill 3 0 2 1 0 2 minecraft:stone");
        h.command("setblock ~2 ~ ~2 glass");
        h.tick();
        require(at(1) == mapping.block("minecraft:stone").value() && at(3) == at(1) &&
                at(2) == mapping.block("minecraft:glass").value(), "ordered writes and relative position");
        h.command("summon experience_orb 5.5 0 2.5 {Value:3,Motion:[0.0d,0.0d,0.0d],Count:4}");
        h.tick();
        const auto dump = h.engine->dump();
        require(dump.overworld().entities.size() == 1 &&
                dump.overworld().entities.front().kind == EntityKind::experience_orb, "summoned orb");
    }
}

CIRCUIT_TEST("loopback experience publishes level-only changes and validates units and targets") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto xp = h.packet("set_experience");
        h.selected({xp});
        h.command("xp set Alice -1 levels");
        h.command("xp set Other 7 levels");
        h.command("xp add @s 2 bars");
        h.tick();
        require(h.engine->player(player)->xp_level == 0 && h.selected({xp}).empty(), "bad experience commands");
        h.command("experience add @s 7 levels");
        h.tick();
        require(h.engine->player(player)->xp_level == 7 &&
                h.selected({xp}) == std::vector<Bytes>{h.wire.set_experience(0, 7, 0)}, "level only");
        h.command("xp add Alice -2 levels");
        h.tick();
        require(h.engine->player(player)->xp_level == 5 &&
                h.selected({xp}) == std::vector<Bytes>{h.wire.set_experience(0, 5, 0)}, "negative increment");
        const auto content = h.packet("container_set_content");
        h.command("xp set Alice 50 points");
        h.tick();
        require(h.selected({xp, content}).empty(), "a rejected point count changes neither balance nor inventory");
        h.command("xp set Alice 30 levels");
        h.command("xp set Alice 50 points");
        h.tick();
        require(h.selected({xp, content}) == std::vector<Bytes>{h.wire.set_experience(50.0f / 112, 30, 0)},
                "validate against a new level in the same tick");
        h.command("xp set Alice 3 levels");
        h.command("xp set Alice 50 points");
        h.tick();
        require(h.selected({xp, content}) == std::vector<Bytes>{h.wire.set_experience(50.0f / 112, 3, 0)},
                "rejection preserves an earlier successful change");
        h.command("xp set Alice 3 levels");
        h.tick();
        require(h.selected({xp, content}) == std::vector<Bytes>{h.wire.set_experience(50.0f / 112, 3, 0)},
                "acknowledge setting the same level");
    }
}

CIRCUIT_TEST("play batching uses a preceding rotation for piston placement in the same tick") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.give(36, items::by_name("minecraft:piston").value());
        h.tick();
        h.input(h.play("move_player_rot").f32(90).f32(30).u8(1).take());
        h.input(h.play("use_item_on").varint(0).position({-3, -1, 0}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                    .boolean(false).boolean(false).varint(1).take());
        h.tick();
        require(h.engine->block(level, {-3, 0, 0}) == blocks::piston(Direction::east), "piston faces the player");
    }
}

CIRCUIT_TEST("play batching sends collected experience before changed slots only on the pickup tick") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command("summon experience_orb 0.5 0 0.5 {Value:3,Motion:[0.0d,0.0d,0.0d]}");
        h.tick();
        const auto slot = h.packet("container_set_slot"), xp = h.packet("set_experience");
        h.selected({});
        h.tick({SetPlayerSlot{player, 36, {items::oak_log, 1}}});
        const auto collected = h.selected({slot, xp});
        require(collected.size() == 2 && protocol::open_packet(collected[0])->id == xp &&
                protocol::open_packet(collected[1])->id == slot, "points before repaired slots");
        h.command("xp add @s 1 points");
        h.tick({SetPlayerSlot{player, 36, {items::oak_log, 2}}});
        const auto ordinary = h.selected({slot, xp});
        require(ordinary.size() == 2 && protocol::open_packet(ordinary[0])->id == slot &&
                protocol::open_packet(ordinary[1])->id == xp, "normal inventory order restored");
    }
}

CIRCUIT_TEST("play batching chooses a loaded spawn column and preserves the world spawn when the radius changes") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, true, {}, true);
        h.join();
        h.tick();
        bool moved = false;
        for (int i = 0; i < 3; ++i) {
            if (i == 2) h.command("gamerule spawnRadius 0");
            h.command("kill");
            h.tick();
            h.selected({});
            h.input(h.play("client_command").varint(0).take());
            h.tick();
            h.confirm(i + 2);
            const auto at = h.engine->player(player)->avatar->position;
            require(at.y == 0 && at.x >= -9.5 && at.x <= 10.5 && at.z >= -9.5 && at.z <= 10.5, "spawn range");
            if (i == 2) require(at == spawn && moved, "zero radius selects the center");
            else moved |= at != spawn;
            const auto home = h.wire.spawn_position({0, 0, 0}, 0);
            require(h.selected({h.packet("set_default_spawn_position")}) == std::vector{home, home},
                    "the advertised center is independent of the chosen column");
        }
    }
}

CIRCUIT_TEST("death clears slots before health and respawn repeats experience on either side of the new menu") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool away : {false, true}) {
            Host h(version, player_rules, nullptr, 1, true);
            h.join();
            h.tick();
            if (away) {
                h.command("tp 40.5 0 0.5");
                h.tick();
                h.confirm(2);
            }
            h.give(36, items::oak_log, 16);
            h.tick();
            h.command("gamemode survival");
            h.command("xp add @s 3 levels");
            h.tick();
            require(h.engine->player(player)->xp_level == 3, "levels before death");
            const auto slot = h.packet("container_set_slot"), health = h.packet("set_health");
            const auto xp = h.packet("set_experience"), menu = h.packet("container_set_content");
            const auto ids = [](const auto& packets) {
                std::vector<int> result;
                for (const auto& packet : packets) result.push_back(protocol::open_packet(packet)->id);
                return result;
            };
            h.selected({});
            h.command("kill");
            h.tick();
            require(ids(h.selected({slot, health, xp})) == std::vector{slot, health}, "drop slots before zero health");
            h.input(h.play("client_command").varint(0).take());
            h.tick();
            const auto home = h.packet("set_default_spawn_position");
            const std::vector order{h.packet("respawn"), h.packet("player_position"), home, xp, home,
                                    h.packet("game_event"), h.packet("entity_event"), h.packet("commands"),
                                    h.packet("set_chunk_cache_center"), menu, health, xp};
            const auto packets = h.selected(order);
            require(ids(packets) == order, "respawn packet sequence");
            require(packets[3] == h.wire.set_experience(0, 0, 0) && packets[3] == packets.back(), "reset XP twice");
            h.tick();
            require(h.selected({health, xp, menu}).empty(), "no repeated first vitals");
        }
    }
}

CIRCUIT_TEST("loopback effect commands keep rule order and clear lingering levels on each protocol") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.command("effect give Alice speed 0");
        h.command("effect give nobody speed 1");
        h.command("effect give Alice speed 20 256");
        h.command("effect give Alice minecraft:none 3");
        h.tick();
        require(h.engine->player(player)->avatar->living.effects.empty(), "invalid arguments");
        h.command("effect give @s minecraft:speed infinite 1 true");
        h.tick();
        const auto state = h.engine->player(player)->avatar->living;
        require(state.effects.size() == 1 && state.effects.front().id == effects::id("speed").value() &&
                state.effects.front().levels.front() == effects::Level{1, -1, false, false, false}, "hidden indefinite speed");
        h.command("effect give @a haste 30");
        h.command("effect clear @s");
        h.tick();
        require(h.engine->player(player)->avatar->living.effects.empty(), "clear includes effects admitted earlier this tick");
        h.command("kill Alice");
        h.tick();
        require(h.engine->player(player)->avatar->living.dead && h.sessions.size() == 1, "creative death");
    }
}
} // namespace
} // namespace circuit::test::avatar
