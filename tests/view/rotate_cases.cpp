// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <limits>

namespace circuit::test::avatar {
namespace {
std::vector<Bytes> turns(Host& h) {
    return h.selected({h.packet("player_rotation"), h.packet("player_look_at"),
                       h.packet("player_position"), h.packet("system_chat")});
}

void check_feedback(Host& h, const Bytes& body) {
    protocol::Reader in(body);
    require(in.varint() == h.packet("system_chat"), "command feedback follows the rotation");
    const auto reply = protocol::nbt::read_network(in).value();
    require(reply.find("translate") && reply.find("translate")->text() == "commands.rotate.success" &&
            reply.find("with") && reply.find("with")->items().size() == 1, "translated reply with one player");
    const auto& player_name = reply.find("with")->items().front();
    require(player_name.find("text") && player_name.find("text")->text() == "Alice" &&
            player_name.find(h.bundle.protocol == 769 ? "hoverEvent" : "hover_event") &&
            player_name.find(h.bundle.protocol == 769 ? "clickEvent" : "click_event") &&
            in.boolean() == false && !in.remaining(), "versioned interactive name, outside the action bar");
}

void check_angles(Host& h, std::string_view command, float yaw, float pitch) {
    h.command(command);
    h.tick();
    const auto packets = turns(h);
    require(packets.size() == 2, "one rotation and one success message without teleport");
    protocol::Reader in(packets.front());
    require(in.varint() == h.packet("player_rotation") && in.f32() == yaw && in.f32() == pitch &&
            !in.remaining(), "raw angle pair");
    check_feedback(h, packets.back());
}

CIRCUIT_TEST("rotate sends raw angles and uses the last accepted client pose on both versions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.input(h.play("move_player_rot").f32(10).f32(20).u8(1).take());
        h.tick();
        turns(h);
        check_angles(h, "rotate @s 30 45", 30, 45);
        check_angles(h, "rotate @s ~5 ~-15", 15, 5);
        check_angles(h, "rotate Alice 180 270", 180, 270);
        check_angles(h, "rotate @p -270 -124", -270, -124);
        check_angles(h, "rotate @s 540 -540", 540, -540);
        check_angles(h, "rotate @s ~ ~", 10, 20);
        check_angles(h, "rotate @s .5 -.2", 0.5f, -0.2f);
        require(h.engine->player(player)->avatar->yaw == 10 && h.engine->player(player)->avatar->pitch == 20,
                "sending angles alone does not simulate incoming movement");
    }
}

CIRCUIT_TEST("rotate facing resolves points and tracked players without teleporting") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        turns(h);
        const auto check = [&](std::string_view command, Vec3 expected, int anchor = -1) {
            h.command(command);
            h.tick();
            const auto packets = turns(h);
            require(packets.size() == 2, "one look-at and one reply");
            protocol::Reader in(packets.front());
            require(in.varint() == h.packet("player_look_at") && in.varint() == 0 &&
                    in.f64() == expected.x && in.f64() == expected.y && in.f64() == expected.z &&
                    in.boolean() == (anchor != -1), "from feet to the expected point");
            if (anchor != -1) require(in.varint() == 1 && in.varint() == anchor, "player and target anchor");
            require(!in.remaining(), "complete look-at payload");
            check_feedback(h, packets.back());
        };
        check("rotate @s facing entity @s eyes", {0.5, 1.6200000047683716, 0.5}, 1);
        check("rotate @s facing entity Alice", spawn, 0);
        check("rotate @s facing ~1 ~ ~-2", {1.5, 0, -1.5});
        check("rotate @s facing ^ ^ ^1", {0.947211891412735, 0, -0.3943851590156555});
        check("rotate @s facing 0 0 -1", {0.5, 0, -0.5});
        check_angles(h, "rotate @s ~12 ~", -168, 0);
        const auto state = h.engine->player(player);
        require(state->avatar->position == spawn && state->avatar->yaw == -180, "server pose faces north");
    }
}

CIRCUIT_TEST("rotate uses same-batch facing for relative angles and local axes on both rules") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            Host h(version, rules, nullptr, 1, true);
            h.join();
            h.tick();
            turns(h);
            h.command("rotate @s facing 0 0 -1");
            h.command("rotate @s ~12 ~");
            h.command("rotate @s 60 20");
            h.command("rotate @s facing ^ ^ ^1");
            h.tick();
            const auto packets = turns(h);
            const auto north = h.wire.player_look_at({0.5, 0, -0.5}, std::nullopt, false);
            require(packets.size() == 8 && packets[0] == north, "four rotations without teleport");
            require(packets[2] == h.wire.player_rotation(-168, 0), "relative angle follows the northward turn");
            require(packets[4] == h.wire.player_rotation(60, 20) && packets[6] == north,
                    "direct angle packets do not turn the local axes");
            for (auto i : {1, 3, 5, 7}) check_feedback(h, packets[i]);
        }
    }
}

CIRCUIT_TEST("rotate limits pending pitch and never uses a proposed position as its origin") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        turns(h);
        h.input(h.play("move_player_rot").f32(90).f32(std::numeric_limits<float>::max()).u8(1).take());
        h.command("rotate @s ~ ~");
        h.command("rotate @s facing ^ ^ ^1");
        h.tick();
        const auto packets = turns(h);
        require(packets.size() == 4 && packets[0] == h.wire.player_rotation(90, 90) &&
                packets[2] == h.wire.player_look_at({0.5, -1, 0.5}, std::nullopt, false),
                "bound incoming pitch before converting angles to table indices");
        h.move(12.5);
        h.command("rotate @s facing ~ ~ ~1");
        h.tick();
        require(h.selected({h.packet("player_look_at")}) ==
                    std::vector<Bytes>{h.wire.player_look_at({0.5, 0, 1.5}, std::nullopt, false)} &&
                h.engine->player(player)->avatar->position == spawn, "rejected move cannot shift the command origin");
    }
}

CIRCUIT_TEST("rotate facing eyes uses the pose under a low ceiling and while flying") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        turns(h);
        const auto eyes = [&](float height) {
            h.command("rotate @s facing entity Alice eyes");
            h.tick();
            const auto packets = turns(h);
            require(packets.size() == 2 && packets[0] == h.wire.player_look_at({0.5, height, 0.5}, 1, true),
                    "track the player's eye height at float precision");
            check_feedback(h, packets.back());
        };
        const auto slab = registry::find_block(h.bundle.schema.content_release, "oak_slab").value();
        const registry::Property top[] = {{"type", "top"}};
        const auto ceiling = BlockState::registered(registry::state_of(slab, top).value());
        h.tick({place({0, 1, 0}, ceiling)});
        eyes(1.27f);
        h.tick({place({0, 1, 0}, blocks::stone())});
        eyes(0.4f);
        h.tick({place({0, 1, 0}, blocks::air())});
        eyes(1.62f);
        if (h.bundle.protocol == 769) h.input(h.play("player_command").varint(1).varint(0).varint(0).take());
        else h.input(h.play("player_input").u8(0x20).take());
        h.tick();
        eyes(1.27f);
        h.input(h.play("player_abilities").u8(2).take());
        h.tick();
        eyes(1.62f);
        h.tick({place({0, 1, 0}, ceiling)});
        eyes(1.27f);
        h.tick({place({0, 1, 0}, blocks::stone())});
        eyes(0.4f);
        h.tick({place({0, 1, 0}, blocks::air())});
        h.command("gamemode spectator");
        h.tick();
        turns(h);
        h.tick({place({0, 1, 0}, blocks::stone())});
        eyes(1.62f);
    }
}

CIRCUIT_TEST("rotate rejects malformed inputs and stays inside the local command gate") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (const bool enabled : {false, true}) {
            Host h(version, player_rules, nullptr, 1, enabled);
            h.join();
            h.tick();
            turns(h);
            for (auto bad : {"rotate", "rotate @s", "rotate @s ~", "rotate @s 1 +2", "rotate @s inf 0",
                             "rotate @s 4e1 0", "rotate @s 1 2 extra", "rotate Unknown 1 2",
                             "rotate @s facing entity", "rotate @s facing entity Alice head",
                             "rotate @s facing ^ ~ ^1", "rotate @s facing 1 2", "rotate @s facing ~ ~ nan"})
                h.command(bad);
            if (!enabled) h.command("rotate @s 10 20");
            h.tick();
            require(turns(h).empty(), "no pose change, teleport or success");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
