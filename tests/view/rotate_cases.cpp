// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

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
