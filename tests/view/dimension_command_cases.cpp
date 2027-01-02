// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/functions.hpp"

namespace circuit::test::avatar {
namespace {
constexpr auto nether = DimensionId::the_nether;
constexpr auto end = DimensionId::the_end;

CIRCUIT_TEST("execute at changes the branch world and origin while as changes only the selected actor") {
    using Reply = server::CommandReport::Reply;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        const std::map<std::string, std::int32_t> rules;
        std::array roster{server::CommandPlayer{player, "Alice", {0.5, 68, -.5}, 1},
                          server::CommandPlayer{{1, 2}, "Bob", {-0.5, 68, .75}, 0},
                          server::CommandPlayer{{1, 3}, "Eve", {.5, 68, -.5}, 0}};
        roster[1].dimension = nether;
        roster[2].dimension = end;
        server::CommandSource source{{0, 68, -1}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                     nullptr, {true, "Alice", roster}};
        const auto run = [&](std::string_view text) { return functions.execute(text, source, h.queue); };
        require(run("execute as Bob if dimension overworld").value().reply == Reply::passed &&
                run("execute as Bob at @s if dimension minecraft:the_nether").value().reply == Reply::passed &&
                run("execute at Eve if dimension overworld").value().reply == Reply::failed, "distinct execution frames");
        require(run("execute if entity @a[name=Eve,distance=..4]").value().reply == Reply::failed &&
                run("execute at Eve if entity @a[name=Eve,distance=..4]").value().reply == Reply::passed &&
                run("execute as Bob if entity @a[name=Alice,dx=1]").value().reply == Reply::passed,
                "distance and hitboxes use the origin's dimension");
        const auto report = run("execute at @a run setblock ~ ~ ~ stone");
        require(report && report->writes == 3, "three destinations from one expansion");
        const auto writes = h.queue.drain();
        require(writes.size() == 3, "one block per player");
        for (std::size_t i = 0; i < writes.size(); ++i)
            require(writes[i].dimension == roster[i].dimension &&
                    contracts::get<SetBlock>(writes[i].body).pos == block_of(roster[i].position),
                    "each entry keeps its branch dimension");
        const auto next = h.queue.next_admission();
        require(!run("execute at @a run fill ~ 255 ~ ~ 256 ~ stone") && !h.queue.size() && h.queue.next_admission() == next,
                "one invalid target rejects the entire group");
        require(!run("execute in nowhere run setblock ~ ~ ~ stone") &&
                !run("execute in the_nether run setblock ~ -1 ~ stone") && !h.queue.size(), "validate dimension and bounds");
        require(run("execute in the_nether run setblock ~ ~ ~ stone").value().writes == 1 &&
                run("execute at Bob in overworld run setblock ~ ~ ~ stone").value().writes == 1 &&
                run("execute at Bob in the_end run setblock ~ ~ ~ stone").value().writes == 1, "both horizontal scale directions");
        const auto scaled = h.queue.drain();
        const auto check = [&](int i, DimensionId d, BlockPos p) {
            require(scaled.at(i).dimension == d && contracts::get<SetBlock>(scaled[i].body).pos == p, "floor after scaling");
        };
        check(0, nether, {0, 68, -1});
        check(1, level, {-4, 68, 6});
        check(2, end, {-4, 68, 6});
        source.level = end;
        require(!run("execute as Bob at @s run setblock ~ ~ ~ stone"), "mismatched sender and authority still fail");
        source.sender.player = "Eve";
        require(run("execute at @s run setblock ~ ~ ~ stone").value().writes == 1 &&
                h.queue.drain().front().dimension == end, "a caller in the End can use the same commands");
    }
}

CIRCUIT_TEST("session setblock, fill, local teleport and item removal stay in the player's current world") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = ns;
        auto& inv = initial.players.emplace_back();
        inv.player = player;
        auto& a = inv.avatar.emplace();
        a.position = {.5, 60, .5};
        a.dimension = nether;
        Host h(version, portal_rules, &initial, 1, true);
        h.join();
        h.tick({ticket(30, {}, 0)});
        h.tick();
        h.command("setblock 2 64 3 stone");
        h.command("fill 3 64 3 5 64 3 stone");
        h.command("setblock 4 -1 3 stone");
        h.command("execute in overworld run setblock 2 64 3 dirt");
        h.tick();
        for (int x = 2; x <= 5; ++x)
            require(h.engine->block(nether, {x, 64, 3}) == blocks::stone(), "every valid cell written in the Nether");
        require(h.engine->block(level, {2, 64, 3}) == registry_block("dirt") &&
                h.engine->block(level, {3, 64, 3}) == blocks::air(), "only explicit redirected write in the overworld");
        for (auto d : {level, nether})
            h.queue.admit(SpawnItem{{4.5, 70., .5}, {}, {items::coal, 2}, 40, 84}, d).value();
        h.tick();
        h.command("kill @e[type=item]");
        h.tick();
        const auto result = h.engine->dump();
        require(result.level(nether).entities.empty() && result.overworld().entities.size() == 1, "items in other worlds survive");
        h.command("tp 18.5 62 4.5");
        h.tick();
        const auto* p = h.sessions.find(h.id);
        require(p && p->dimension == nether && p->position == Vec3{18.5, 62, 4.5} && p->awaiting_position,
                "same-world ticket exchange and teleport");
        h.confirm(2);
        h.tick();
        require(h.engine->player(player)->avatar->dimension == nether && !h.sessions.find(h.id)->awaiting_position,
                "movement confirmation remains on the same connection");
    }
}

void owned_tickets(Host& h, DimensionId dimension, Vec3 position) {
    int load{}, simulate{};
    for (const auto& t : h.engine->dump().tickets) {
        if (t.type == TicketType::player_loading) ++load;
        else if (t.type == TicketType::player_simulation) ++simulate;
        else continue;
        require(t.dimension == dimension && t.center == chunk_of(block_of(position)), "only the accepted landing is retained");
    }
    require(load == 1 && simulate == 1, "both ticket kinds survive");
}

// Recorded: official servers send both angles as relative zeros (seen/sessions).
CIRCUIT_TEST("the console moves a player to another level without turning them") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.input(h.play("move_player_rot").f32(45).f32(-20).u8(1).take());
        h.tick();
        h.selected({});
        h.queue.admit(PlayerTransport{player, PlayerTransport::Mode::teleport, {.5, 200, .5}, 0, 0, 24}, nether).value();
        h.tick();
        require(h.selected({h.packet("player_position")}) ==
                std::vector<Bytes>{h.wire.player_position(2, {.5, 200, .5}, 0, 0, 24)}, "no angles in the packet");
        const auto a = h.engine->player(player).value().avatar.value();
        require(a.dimension == nether && a.yaw == 45 && a.pitch == -20, "nor in the world");
    }
}

CIRCUIT_TEST("dimension teleport publishes one new camera, resolves a cold turn, and scales relative coordinates") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.tick();
        h.selected({});
        const auto changes = std::vector{h.packet("respawn"), h.packet("player_position"), h.packet("level_event")};
        const Vec3 to{-80.5, 64, 42.5};
        h.command("execute in minecraft:the_nether run tp @s -80.5 64 42.5 15 6");
        h.command("execute in the_end run teleport @s 0 0 0");
        h.move(12);
        h.tick();
        auto* p = h.sessions.find(h.id);
        require(p && p->position == to && p->dimension == nether && p->awaiting_position, "one authoritative landing");
        const auto result = h.selected(changes);
        require(result.size() == 2 && result[1] == h.wire.player_position(2, to, 15, 6),
                "one position after respawn without a portal effect");
        owned_tickets(h, nether, to);
        h.confirm(1);
        h.tick();
        require(h.sessions.find(h.id)->awaiting_position, "old confirmation ignored");
        const auto a = h.engine->player(player).value().avatar.value();
        require(a.position == to && a.dimension == nether && a.yaw == 15 && a.pitch == 6 &&
                !a.portal.cooldown, "accepted pose has no portal charge");
        h.confirm(2);
        h.tick();
        h.command("execute in overworld run teleport @s ~ ~ ~");
        h.tick();
        const Vec3 back{-644, 64, 340};
        p = h.sessions.find(h.id);
        require(p && p->position == back && p->dimension == level && p->awaiting_position, "Nether horizontal units scale by eight");
        const auto returned = h.selected(changes);
        require(returned.size() == 2 && returned[1] == h.wire.player_position(3, back, 0, 0, 24), "the client keeps its angles");
        h.confirm(3);
        h.tick();
        owned_tickets(h, level, back);
    }
}

CIRCUIT_TEST("a named destination uses its dimension even when the source and destination coordinates coincide") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        const PlayerKey visitor{8, 9};
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{visitor.hi, visitor.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.command("execute in the_end run tp Bob 0.5 0 0.5 40 30");
        h.tick();
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(2).take());
        h.tick();
        require(h.sessions.find(peer->id())->dimension == end && h.sessions.find(h.id)->dimension == level,
                "a target's transfer does not move the caller");
        h.selected({});
        h.command("tp Bob");
        h.tick();
        const auto a = h.engine->player(player).value().avatar.value();
        require(a.position == spawn && a.dimension == end && a.yaw == 40 && a.pitch == 30, "warm landing beside the destination");
        require(h.selected({h.packet("respawn"), h.packet("level_event")}).size() == 1, "one dimension change");
    }
}

CIRCUIT_TEST("dimension transfer publishes the accepted creative flight state") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool flying : {false, true}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.input(h.play("player_abilities").u8(flying ? 2 : 0).take());
        h.tick();
        h.selected({});
        h.command("execute in the_nether run tp @s 0.5 64 0.5");
        h.tick();
        require(h.sessions.find(h.id)->dimension == nether, "the player arrived in the Nether");
        require(h.selected({h.packet("player_abilities")}) ==
                std::vector<Bytes>{h.wire.player_abilities(flying ? 0x0f : 0x0d, .05f, .1f)},
                "the active flight bit follows the accepted input");
        h.confirm(2);
        h.tick();
        h.input(h.play("player_command").varint(1).varint(h.bundle.protocol == 769 ? 8 : 6).varint(0).take());
        h.sessions.process(h.network, h.out, *h.engine);
        const bool glide = std::ranges::any_of(h.queue.drain(), [](const auto& command) {
            return contracts::holds_alternative<PlayerGlide>(command.body);
        });
        require(glide == !flying, "only active flight prevents a glide request");
    }
}

CIRCUIT_TEST("a preceding death cancels a dimension command without leaving the camera or its tickets behind") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.selected({});
        h.command("kill @s");
        h.command("execute in the_end run tp @s 100 64 0");
        h.tick();
        const auto a = h.engine->player(player).value().avatar.value();
        require(a.living.dead && a.dimension == level && h.sessions.find(h.id)->dimension == level &&
                h.selected({h.packet("respawn"), h.packet("player_position")}).empty(), "death is the only visible outcome");
        h.tick();
        owned_tickets(h, level, spawn);
    }
}
} // namespace
} // namespace circuit::test::avatar
