// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/contracts/replay.hpp>
#include <cmath>

namespace circuit::test::avatar {
namespace {
constexpr PlayerKey visitor{8, 9};

auto join_bob(Host& h) {
    auto peer = h.network.connect(h.bundle.protocol);
    h.network.admit({peer, {protocol::Uuid{visitor.hi, visitor.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
    h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
    h.tick();
    return peer;
}

void confirm_teleport(Host& h, int number) {
    h.confirm(number);
    h.tick();
    require(!h.sessions.find(h.id)->awaiting_position, "confirm current teleport");
}

CIRCUIT_TEST("an execute teleport preserves relative packet axes and confirms the last authoritative landing") {
    for (const auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto menu = view::operator_menu(bundle, 2, true, false, {.spawnpoint = true});
        Host h(game, portal_rules, nullptr, 1, true, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, menu.help);
        h.join();
        h.tick();
        h.selected({});
        h.command("execute positioned 1.5 0 1.5 run tp @s ~1 ~ ~2");
        h.tick();
        const auto packets = h.selected({h.packet("player_position")});
        require(packets.size() == 1 && h.sessions.find(h.id)->awaiting_position, "single confirmation transaction");
        protocol::Reader in(packets.front());
        require(in.varint() == h.packet("player_position") && in.varint() == 2 &&
                in.f64() == 2 && in.f64() == 0 && in.f64() == 3 &&
                in.f64() == 0 && in.f64() == 0 && in.f64() == 0 &&
                in.f32() == 0 && in.f32() == 0 && in.i32() == 255 && !in.remaining(), "packet deltas from player");
        confirm_teleport(h, 2);
        require(h.sessions.find(h.id)->position == Vec3{2.5, 0, 3.5} &&
                h.engine->player(player)->avatar->position == Vec3{2.5, 0, 3.5}, "camera and avatar agree");
    }
}

CIRCUIT_TEST("teleports resolve world and local offsets and preserve normalized replay inputs") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto position = h.packet("player_position");
        h.selected({});
        const auto before = h.engine->dump();
        h.command("teleport ~1 ~ ~-2.5");
        h.sessions.process(h.network, h.out, *h.engine);
        h.sessions.prepare_tick(*h.engine);
        const TickInput tick{h.engine->time() + 1, h.queue.drain()};
        const auto copy = decode_tick_input(encode_tick_input(tick)).value();
        require(copy == tick, "replay contains resolved inputs without command text");
        Host replay(game, player_rules, &before);
        h.engine->advance(tick.commands);
        replay.engine->advance(copy.commands);
        require(replay.engine->dump() == h.engine->dump(), "identical restored world after the same relocation");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const Vec3 there{1.5, 0, -2};
        require(h.selected({position}) == std::vector<Bytes>{h.wire.player_position(2, there, 0, 0)},
                "relative integers do not center and crossing a column publishes once");
        confirm_teleport(h, 2);
        h.command("tp @s ^ ^ ^1 ~-90 ~15");
        h.tick();
        const auto current = h.engine->player(player)->avatar.value();
        require(std::abs(current.position.x - 1.5) < 0.0001 && std::abs(current.position.z + 1) < 0.0001 &&
                current.position.y == 0 && current.yaw == -90 && current.pitch == 15 &&
                h.selected({position}) == std::vector<Bytes>{h.wire.player_position(3, current.position, -90, 15)},
                "local forward resolved with previous axes, then turn");
        confirm_teleport(h, 3);
        h.command("tp @s ~ ~ ~ facing ~1 ~ ~");
        h.tick();
        const auto turned = h.engine->player(player)->avatar.value();
        require(turned.yaw == -90 && turned.pitch == 0 && turned.position == current.position, "face a relative point");
    }
}

CIRCUIT_TEST("filtered teleports isolate the target and inherit a destination player's pose") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        auto peer = join_bob(h);
        const auto position = h.packet("player_position");
        h.selected({});
        std::size_t seen{};
        h.selected(peer->id(), seen, {});
        h.command("gamemode survival @a[name=Bob,limit=1]");
        h.command("tp @p[name=!Alice] ~3 ~ ~4 45 10");
        h.tick();
        const Vec3 there{3.5, 0, 4.5};
        const auto bob = h.engine->player(visitor)->avatar.value();
        require(bob.position == there && bob.game_mode == 0 && bob.yaw == 45 && bob.pitch == 10,
                "mode and placement belong to the selected player");
        require(h.selected({position}).empty() &&
                h.selected(peer->id(), seen, {position}) == std::vector<Bytes>{h.wire.player_position(2, there, 45, 10)},
                "observer receives no position confirmation");
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(2).take());
        h.tick();
        h.command("tp @a[distance=5,limit=1] ~1 ~ ~-1 ~-90 ~");
        h.tick();
        const Vec3 moved{1.5, 0, -0.5};
        require(h.selected(peer->id(), seen, {position}) == std::vector<Bytes>{h.wire.player_position(3, moved, -90, 0)},
                "executor position and angles define relative axes");
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(3).take());
        h.tick();
        h.command("tp Bob");
        h.tick();
        require(h.selected({position}) == std::vector<Bytes>{h.wire.player_position(2, moved, -90, 0)},
                "implicit sender inherits the other player's position and rotation");
        confirm_teleport(h, 2);
        h.command("tp @s 0 0 0 facing entity Bob eyes");
        h.tick();
        const auto p = h.engine->player(player)->avatar.value();
        require(p.position == spawn && p.yaw == -135 && p.pitch < -45 && p.pitch > -55,
                "look from destination feet toward the selected eyes");
        confirm_teleport(h, 3);
        h.command("teleport Alice @a[name=Bob,limit=1]");
        h.tick();
        require(h.engine->player(player)->avatar->position == moved && h.engine->player(visitor)->avatar->position == moved,
                "explicit target and filtered destination");
        confirm_teleport(h, 4);
        h.command("rotate @p[name=Bob] 30 25");
        h.tick();
        require(h.selected(peer->id(), seen, {h.packet("player_rotation")}) == std::vector<Bytes>{h.wire.player_rotation(30, 25)},
                "rotation shares the selector without teleporting the sender");
    }
}

CIRCUIT_TEST("unauthorized and historical command paths do not acquire new teleport syntax") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int path : {0, 1, 2}) {
            Host h(game, path == 1 ? identity_rules : player_rules, nullptr, 1, path != 0, {}, false, 2, false,
                   runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(),
                   path == 2 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
            h.join();
            h.tick();
            h.selected({});
            h.command("tp ~1 ~ ~1");
            h.command("tp @s ^ ^ ^1 ~ ~");
            h.command("tp @s 1 0 0 facing 2 0 0");
            h.command("gamemode survival @a[limit=1]");
            h.command("gamemode survival @a");
            h.command("gamemode survival @a[limit=2]");
            h.command("rotate @s[name=Alice] 1 2");
            h.tick();
            const auto& p = *h.sessions.find(h.id);
            require(p.position == spawn && p.profile.game_mode == 1 && !p.awaiting_position &&
                    h.selected({h.packet("player_position"), h.packet("player_rotation"), h.packet("game_event")}).empty(),
                    "no extension on denied or historical path");
        }
    }
}

CIRCUIT_TEST("teleport selectors re-evaluate players after departure and defer distant turns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        auto peer = join_bob(h);
        h.command("gamemode spectator @p[name=!Alice]");
        h.tick();
        require(h.sessions.find(peer->id())->profile.game_mode == 3, "separate spectator");
        h.network.leave(peer->id());
        h.tick();
        h.selected({});
        h.command("tp @p[name=!Alice] 1 2 3");
        h.command("tp @s @a[gamemode=spectator,limit=1]");
        h.tick();
        const auto position = h.packet("player_position");
        require(h.selected({position}).empty() && h.sessions.find(h.id)->position == spawn, "departed player no longer qualifies");
        auto next = join_bob(h);
        require(next->id() != peer->id(), "new connection slot");
        std::size_t read{};
        h.selected(next->id(), read, {});
        h.command("tp @a[name=Bob,limit=1] ~112 ~ ~ ~90 ~");
        h.tick();
        require(h.selected(next->id(), read, {position}).empty() && h.sessions.find(next->id())->awaiting_position,
                "wait for the new column before publishing the turn");
        h.tick();
        const Vec3 there{112.5, 0, 0.5};
        require(h.selected(next->id(), read, {position}) == std::vector<Bytes>{h.wire.player_position(2, there, 90, 0)} &&
                h.selected({position}).empty(), "only the new connection sees the confirmation");
    }
}

CIRCUIT_TEST("an attached spectator keeps the old camera on refusal and detaches exactly once on success") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const auto peer = join_bob(h);
        const auto id = peer->id();
        const auto alice = h.sessions.find(h.id)->number;
        const auto bob = h.sessions.find(id)->number;
        h.command("gamemode spectator @a[limit=1,name=Bob]");
        h.tick();
        require(h.sessions.find(id)->profile.game_mode == 3, "spectator mode for the selected player");
        std::size_t cursor{};
        h.selected(id, cursor, {});
        h.selected({});
        const std::vector packets{h.packet("set_camera"), h.packet("player_position")};
        h.network.receive(id, h.play("interact").varint(alice).varint(1).boolean(false).take());
        h.tick();
        require(h.selected(id, cursor, packets) == std::vector<Bytes>{
                    h.wire.set_camera(alice), h.wire.player_position(2, spawn, 0, 0)}, "attached to Alice");
        h.network.receive(id, h.play("accept_teleportation").varint(2).take());
        h.tick();
        const auto next = h.queue.next_admission();
        h.queue = CommandQueue(1, next);
        h.command("tp @a[limit=1,gamemode=spectator] ~1 ~ ~ 30 0");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.selected(id, cursor, packets).empty() && h.queue.size() == 0 && h.queue.next_admission() == next,
                "same-column relocation and immediate turn must fit together");
        h.queue = CommandQueue(65536, next);
        h.command("tp @a[limit=1,gamemode=spectator] ~1 ~ ~ 30 0");
        h.tick();
        require(h.selected(id, cursor, packets) == std::vector<Bytes>{
                    h.wire.set_camera(bob), h.wire.player_position(3, {1.5, 0, 0.5}, 30, 0)} &&
                h.selected(packets).empty(), "detach and reposition the spectator only");
        h.network.receive(id, h.play("accept_teleportation").varint(3).take());
        h.tick();
        require(!h.sessions.find(id)->awaiting_position && h.selected(id, cursor, packets).empty(), "no repeated reset");
    }
}

CIRCUIT_TEST("teleport refusal preserves views, queue admissions and camera confirmations") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 1, true);
        h.join();
        h.tick();
        auto peer = join_bob(h);
        h.selected({});
        std::size_t other{};
        h.selected(peer->id(), other, {});
        const auto next = h.queue.next_admission();
        for (auto bad : {"tp", "tp Alice", "tp @p", "tp Nobody", "tp @a 1 1 1", "tp @a[limit=2] 0 0 1",
                         "tp @a[name=Missing,limit=1] ~ ~ ~", "tp @a[sort=random,limit=1] 1 2 3",
                         "tp @s 1 2 3 facing entity Nobody", "tp @s 1 2 3 facing entity Bob head",
                         "tp @s ~ ~ ~ facing ^ ~ ^", "tp @s 1 2 3 facing 4 5", "tp @s ^ ^ ~1 ~ ~",
                         "tp @s ~1 ~ ~ ~ ~inf", "tp ~1.0 ~ ~1e3", "tp @s ~40000000 ~ ~", "tp @s ~ ~5000 ~",
                         "gamemode survival @a[limit=0]", "gamemode survival @a[limit=-2]", "rotate @p[name=Nobody] 0 0"})
            h.command(bad);
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.next_admission() == next && !h.queue.size(), "refusal has no admissions");
        h.queue = CommandQueue(4, next);
        h.command("tp @s ~112 ~ ~ ~10 ~");
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.next_admission() == next && !h.queue.size(), "even the four tickets stay out on exhaustion");
        h.queue = CommandQueue(0, next);
        h.command("rotate @a[name=Bob,limit=1] facing ~2 ~ ~");
        h.command("tp @s ~1 ~ ~");
        h.command("gamemode survival @a[name=Bob,limit=1]");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.queue.next_admission() == next && !h.queue.size(), "no local relocation on a full queue");
        for (auto id : {h.id, peer->id()}) {
            const auto& p = *h.sessions.find(id);
            require(p.position == spawn && !p.awaiting_position && p.profile.game_mode == 1,
                    "no stale target change or confirmation");
        }
        const std::vector ids{h.packet("game_event"), h.packet("player_position"), h.packet("set_camera"), h.packet("player_look_at")};
        require(h.selected(ids).empty() && h.selected(peer->id(), other, ids).empty(), "no packets on refusal");
        h.queue = CommandQueue(16, UINT64_MAX - 4);
        h.command("tp @a[limit=1,name=Bob] ~112 ~ ~");
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.size() == 0 && h.queue.next_admission() == UINT64_MAX - 4 &&
                h.sessions.find(peer->id())->position == spawn, "admission IDs also have to fit before moving any tickets");
    }
}
CIRCUIT_TEST("local player targets use direct admission order and case-sensitive name filters across reconnect") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            Host h(game, rules, nullptr, 1, true, {}, false, 3);
            h.join();
            h.tick();
            const auto lower = [&] {
                auto peer = h.network.connect(h.bundle.protocol);
                h.network.admit({peer, {protocol::Uuid{16, 17}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
                h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
                h.tick();
                return peer;
            };
            auto first = lower();
            const auto second = join_bob(h);
            const auto mode = [&](const auto& peer) { return h.sessions.find(peer->id())->profile.game_mode; };
            h.command("gamemode spectator Bob");
            h.tick();
            require(mode(first) == 3 && mode(second) == 1, "earliest connection wins even over exact spelling");
            h.command("gamemode survival @a[name=Bob,limit=1]");
            h.tick();
            require(mode(first) == 3 && mode(second) == 0, "selector name is case-sensitive");
            h.network.leave(first->id());
            h.tick();
            h.command("gamemode creative BOB");
            h.tick();
            require(mode(second) == 1, "only remaining connection");
            const auto returned = lower();
            require(returned->id().slot == first->id().slot && returned->id().generation != first->id().generation,
                    "earlier connection slot reused");
            const auto original = mode(returned);
            h.command("gamemode survival bob");
            h.tick();
            require(mode(second) == 0 && mode(returned) == original, "a rejoin cannot reclaim the former tie priority");
            h.command("tp BoB ~2 ~ ~");
            h.tick();
            require(h.sessions.find(second->id())->position == Vec3{2.5, 0, 0.5} &&
                    h.sessions.find(returned->id())->position == spawn, "relocation uses the same identity");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar
