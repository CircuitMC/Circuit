// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"

namespace circuit::test::avatar {
namespace {
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};

struct FlightHost : Host {
    explicit FlightHost(const char* version, bool commands = false, std::uint8_t mode = 0, bool allow = false)
        : Host(version, player_rules, nullptr, mode, commands, {}, false, 2, allow, engine_under_test()) {}
};

void position(Host& h, double y, bool ground = false, double x = 0.5) {
    h.input(h.play("move_player_pos").f64(x).f64(y).f64(0.5).u8(ground).take());
}

void online(Host& h, int ticks) {
    for (int i = 0; i < ticks; ++i) h.tick();
    require(h.sessions.find(h.id) && !h.network.delivered(h.id).kicked, "connection remains live");
}

void expires(Host& h) {
    online(h, 80);
    h.tick();
    require(!h.sessions.find(h.id) && h.network.delivered(h.id).kicked == "translate:multiplayer.disconnect.flying",
            "disconnect on the 81st tick of unsupported hovering");
}

CIRCUIT_TEST("flight at login uses the saved creative ability for both the packet and glide requests") {
    for (const auto version : versions) for (const bool flying : {false, true}) {
        WorldDump saved;
        saved.entity_namespace = ns;
        saved.next_entity_id = 1;
        auto& inv = saved.players.emplace_back();
        inv.player = player;
        inv.avatar.emplace().position = spawn;
        inv.avatar->game_mode = 1;
        inv.profile.flying = flying;
        Host h(version, portal_rules, &saved, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick();
        require(h.selected({h.packet("player_abilities")}) ==
                std::vector<Bytes>{h.wire.player_abilities(flying ? 0x0f : 0x0d, .05f, .1f)}, "saved abilities on login");
        h.input(h.play("player_command").varint(h.sessions.find(h.id)->number)
                .varint(h.bundle.protocol == 769 ? 8 : 6).varint(0).take());
        h.sessions.process(h.network, h.out, *h.engine);
        const auto glide = std::ranges::any_of(h.queue.drain(), [](const auto& input) {
            return contracts::holds_alternative<PlayerGlide>(input.body);
        });
        require(glide == !flying, "the session agrees with the flag it sent");
    }
}

CIRCUIT_TEST("flight command relocation precedes the first void health loss") {
    for (const auto version : versions) {
        FlightHost h(version, true);
        h.join();
        h.tick();
        const auto types = std::vector{h.packet("player_position"), h.packet("set_health")};
        h.selected(types);
        h.command("tp Alice 0.5 -129 0.5");
        h.tick();
        require(h.selected(types) == std::vector<Bytes>{h.wire.player_position(2, {0.5, -129, 0.5}, 0, 0),
                                                        h.wire.set_health(16, 20, 5)},
                "one authoritative position followed by the new health in the same publication");
        h.confirm(2);
        h.tick();
        require(h.selected(types).empty(), "confirmation does not repeat the health update");
    }
}

CIRCUIT_TEST("flight needs an accepted follow-up after leaving the floor on both protocols") {
    for (const auto version : versions) {
        for (std::string_view name : {"move_player_pos", "move_player_rot", "move_player_pos_rot", "move_player_status_only"}) {
            FlightHost h(version);
            h.join();
            h.tick();
            position(h, 5);
            online(h, 100);
            require(h.engine->player(player)->avatar->position.y == 5, "first ascent accepted");
            auto report = h.play(name);
            if (name == "move_player_pos" || name == "move_player_pos_rot") report.f64(0.5).f64(5).f64(0.5);
            if (name == "move_player_rot" || name == "move_player_pos_rot") report.f32(90).f32(20);
            h.input(report.u8(1).take());
            expires(h);
        }
    }
}

CIRCUIT_TEST("flight counts simulation ticks through bursts and resets on landing within a batch") {
    for (const auto version : versions) {
        FlightHost h(version);
        h.join();
        h.tick();
        for (int i = 0; i < 100; ++i) position(h, 2);
        online(h, 79);
        for (int i = 0; i < 10; ++i) h.sessions.publish(*h.engine, h.out);
        position(h, 0, true);
        position(h, 2);
        online(h, 12);
        position(h, 2, true);
        expires(h);
    }
}

CIRCUIT_TEST("flight uses accepted vertical deltas and the expanded destination body") {
    for (const auto version : versions) {
        for (double y : {0.612499, 0.6125, 0.612501, 5.0 - 0.031251, 5.0 - 0.03125, 5.0 - 0.031249}) {
            FlightHost h(version);
            h.join();
            h.tick();
            position(h, y < 1 ? y : 5);
            h.tick();
            position(h, y);
            if (y == 0.612499 || y == 5.0 - 0.031251) online(h, 85);
            else expires(h);
        }
    }
}

CIRCUIT_TEST("flight distinguishes actual contact with a ledge from a claimed ground bit") {
    for (const auto version : versions) {
        for (const auto x : {1.2999, 1.3, 1.3001}) {
            FlightHost h(version);
            h.join();
            h.tick();
            h.tick({place({0, 0, 0}, blocks::stone())});
            require(h.engine->block(level, {0, 0, 0}) == blocks::stone(), "ledge in a loaded column");
            position(h, 1, true, x);
            h.tick();
            position(h, 5, true, x);
            if (x < 1.3) online(h, 85);
            else expires(h);
        }
    }
}

CIRCUIT_TEST("flight uses pose for non-solid surroundings and accepts tiny gaps at departure") {
    for (const auto version : versions) {
        for (int pose = 0; pose < 3; ++pose) {
            FlightHost h(version);
            h.join();
            h.tick();
            const auto light = registry::find_block(h.bundle.schema.content_release, "light").value();
            const auto state = BlockState::registered(registry::block(light).default_state);
            const BlockPos at{0, pose == 2 ? 5 : 6, 0};
            h.tick({place(at, state)});
            require(h.engine->block(level, at) == state, "non-solid light cell in a loaded column");
            if (pose) {
                if (h.bundle.protocol < 770) h.input(h.play("player_command").varint(1).varint(0).varint(0).take());
                else h.input(h.play("player_input").u8(0x20).take());
            }
            position(h, 0.000001);
            position(h, 4.2);
            if (pose == 1) expires(h);
            else online(h, 90);
        }
    }
}

CIRCUIT_TEST("flight ignores unconfirmed movement and server generated rotations") {
    for (const auto version : versions) {
        FlightHost h(version, true);
        h.join();
        h.tick();
        h.command("tp Alice 0.5 5 0.5");
        h.tick();
        h.confirm(1);
        position(h, 5);
        position(h, 5);
        online(h, 92);
        require(h.sessions.find(h.id)->awaiting_position, "stale ID did not unlock the teleport");
        h.confirm(2);
        h.command("rotate Alice facing 1 1 1");
        online(h, 96);
        position(h, 5);
        expires(h);
    }
}

CIRCUIT_TEST("flight derives initial stationary contact from elapsed time after a grounded command teleport") {
    for (const auto version : versions) {
        for (const auto gap : {"0.1", "0.125", "0.25"}) {
            for (int delay = 23; delay <= 27; ++delay) {
                FlightHost h(version, true);
                h.join();
                h.tick();
                h.command(std::string("tp Alice 0.5 ") + gap + " 0.5");
                h.tick();
                h.confirm(2);
                online(h, delay);
                position(h, 5);
                const bool supported = delay == 25 || (std::string_view(gap) != "0.25" && delay % 2);
                if (supported) online(h, 85);
                else expires(h);
            }
        }
    }
}

CIRCUIT_TEST("flight stops at a rejected move until the new correction is confirmed") {
    for (const auto version : versions) {
        FlightHost h(version);
        h.join();
        h.tick();
        position(h, 3);
        position(h, 3);
        online(h, 79);
        position(h, 100);
        online(h, 5);
        require(h.sessions.find(h.id)->awaiting_position && h.engine->player(player)->avatar->position.y == 3,
                "an out-of-reach request corrects to the last accepted pose");
        h.confirm(2);
        position(h, 3);
        expires(h);
    }
}

CIRCUIT_TEST("flight exempts permitted modes and allow-flight without granting abilities") {
    for (const auto version : versions) {
        for (const auto mode : {0, 1, 3}) {
            FlightHost h(version, true, mode == 1 ? 1 : 0, mode == 0);
            h.join();
            h.tick();
            if (mode == 3) {
                h.command("gamemode spectator");
                h.tick();
            }
            h.selected({});
            position(h, 3);
            position(h, 3);
            online(h, 100);
            require(h.selected({h.packet("player_abilities")}).empty() &&
                    h.engine->player(player)->avatar->game_mode == mode, "no new abilities or game mode");
        }
    }
}

CIRCUIT_TEST("flight restarts only on fresh evidence after privilege and levitation changes") {
    for (const auto version : versions) {
        for (const bool effect : {true, false}) {
            FlightHost h(version, true);
            h.join();
            h.tick();
            position(h, 4);
            position(h, 4);
            online(h, 80);
            const auto levitation = effects::id("levitation").value();
            if (effect) h.tick({PlayerEffect{player, levitation, 0, 3}});
            else {
                h.command("gamemode creative");
                h.tick();
                h.command("gamemode survival");
            }
            online(h, 90);
            position(h, 4);
            expires(h);
        }
    }
}

CIRCUIT_TEST("flight disconnect ends only that generation and cleans the accepted presence") {
    for (const auto version : versions) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto other = peer->id();
        h.network.admit({peer, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(other, h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::size_t offset{};
        const auto types = std::vector{h.packet("player_info_remove")};
        h.selected(other, offset, types);
        const auto first = h.id;
        position(h, 3);
        position(h, 3);
        expires(h);
        require(h.sessions.size() == 1 && h.sessions.find(other), "only the hovering player left");
        h.tick();
        const auto after = h.engine->dump();
        require(after.overworld().presences.size() == 1 && after.tickets.size() == 2 && !h.queue.size(),
                "only the observer retains tickets and a presence");
        require(h.selected(other, offset, types) == std::vector<Bytes>{h.wire.player_info_remove({{player.hi, player.lo}})},
                "one observer notification including the stale close");
        h.join();
        require(h.id.slot == first.slot && h.id.generation != first.generation, "connection slot reused");
        online(h, 90);
        position(h, 3);
        expires(h);
    }
}

CIRCUIT_TEST("flight resets a pending timeout across death and a confirmed respawn") {
    for (const auto version : versions) {
        Host h(version, player_rules);
        h.join();
        h.tick();
        position(h, 4);
        position(h, 4);
        online(h, 80);
        h.tick({PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}});
        require(h.engine->player(player)->avatar->living.dead, "death wins over a pending timeout");
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        h.confirm(2);
        position(h, 4);
        online(h, 90);
        position(h, 4);
        expires(h);
    }
}

CIRCUIT_TEST("flight compares the accepted burst with the server, strict and oracle factories") {
    for (const auto version : versions) {
        for (const auto& engine : {runtime::server_engine_factory(), runtime::strict_engine_factory(), oracle::oracle_engine_factory()}) {
            Host h(version, player_rules, nullptr, 0, true, {}, false, 2, false, engine);
            h.join();
            h.tick();
            // Both official servers answer the jump with one teleport to the
            // height reached and drop the report after it: nothing hovers
            // until the client confirms and reports that height again.
            const auto types = std::vector{h.packet("player_position")};
            h.selected(types);
            position(h, 4);
            position(h, 60);
            position(h, 4);
            online(h, 100);
            require(h.selected(types) == std::vector<Bytes>{h.wire.player_position(2, {0.5, 4, 0.5}, 0, 0)},
                    "one teleport for the refused jump");
            h.confirm(2);
            position(h, 4);
            expires(h);
        }
    }
}

} // namespace
} // namespace circuit::test::avatar
