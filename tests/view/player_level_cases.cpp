// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <algorithm>

namespace {
using namespace circuit;
using namespace circuit::test;
using namespace circuit::test::avatar;
using avatar::player; // and not the rules of that name
constexpr auto end_world = DimensionId::the_end;
constexpr auto underworld = DimensionId::the_nether;

server::Wire::JoinGame info(Host& h, DimensionId d, std::uint8_t cooldown = 0, std::uint8_t keep = 0) {
    const auto& p = *h.sessions.find(h.id);
    const auto& types = *server::synced_registries(h.bundle.protocol);
    const auto type = server::registry_index(types, "minecraft:dimension_type", dimension_name(d)).value();
    server::Wire::JoinGame j{p.number, 2, 2, 1, type, static_cast<std::uint8_t>(p.profile.game_mode)};
    j.dimensions = level_order;
    j.dimension = d;
    j.sea_level = d == end_world ? 0 : d == underworld ? 32 : -63;
    j.portal_cooldown = cooldown;
    j.keep_data = keep;
    return j;
}

void home(Host& h, DimensionId expected) {
    const auto* p = h.sessions.find(h.id);
    const auto a = h.engine->player(player)->avatar.value();
    require(p && p->dimension == expected && a.dimension == expected && p->position == a.position,
            "the simulation and the camera agree on the player's level");
    unsigned load{}, simulate{};
    for (const auto& t : h.engine->dump().tickets) {
        if (t.type == TicketType::player_loading) ++load;
        else if (t.type == TicketType::player_simulation) ++simulate;
        else continue;
        require(t.dimension == expected && t.center == chunk_of(block_of(a.position)), "no retained source ticket");
    }
    require(load == 1 && simulate == 1, "one pair of owned tickets");
}

CIRCUIT_TEST("session transfers carry the observed End arrival packets, then wait for exactly one credits reply") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1);
        h.join();
        h.tick();
        const auto gate = registry_block("end_portal");
        h.tick({place({}, gate), SetPlayerSlot{player, 36, {items::coal, 3}}});
        require(h.engine->player(player)->avatar->portal.end_entry, "pending End contact");
        const auto open = h.selected({h.packet("login")});
        require(open == std::vector<Bytes>{h.wire.join_game(info(h, level))}, "login advertises all supported dimensions");
        h.tick();
        const auto fields = std::vector{h.packet("respawn"), h.packet("player_position"), h.packet("set_chunk_cache_center"),
                                        h.packet("set_held_slot"), h.packet("level_event"), h.packet("set_health"),
                                        h.packet("set_experience")};
        require(h.sessions.find(h.id) && h.sessions.find(h.id)->awaiting_position, "new teleport confirmation is required");
        require(h.selected(fields) == std::vector<Bytes>{
                    h.wire.respawn(info(h, end_world, 10, 3)),
                    h.wire.player_position(2, {100.5, 49, .5}, 90, 0, 496), h.wire.chunk_center(6, 0),
                    h.wire.set_held_slot(0), h.wire.level_event(1032, {}, 0, false),
                    h.wire.set_health(20, 20, 5), h.wire.set_experience(0, 0, 0)}, "one ordered arrival and one effect");
        h.confirm(1);
        h.move(2.5);
        h.tick();
        home(h, end_world);
        require(h.sessions.find(h.id)->awaiting_position, "old reply cannot authorize a move in the new world");
        h.confirm(2);
        for (int i = 1; i < 10; ++i) h.tick();
        require(!h.sessions.find(h.id)->awaiting_position, "current confirmation");
        h.queue.admit(place({100, 49, 0}, gate), end_world).value();
        h.tick();
        h.selected({});
        h.tick();
        require(h.engine->player(player)->avatar->awaiting_credits &&
                h.selected({h.packet("game_event"), h.packet("respawn")}) == std::vector<Bytes>{h.wire.win_game()},
                "the initial exit pauses before changing the player's world");
        h.move(3.5);
        h.tick();
        require(h.selected({h.packet("game_event"), h.packet("respawn")}).empty() &&
                h.engine->dump().level(end_world).presences.empty(), "no second credits packet or active body");
        for (int i = 0; i < 2; ++i) h.input(h.play("client_command").varint(0).take());
        h.tick();
        require(h.selected({h.packet("respawn"), h.packet("player_position"), h.packet("level_event")}) ==
                    std::vector<Bytes>{h.wire.respawn(info(h, level, 0, 1)), h.wire.player_position(3, spawn, 0, 0)},
                "the exit returns through the respawn path once and without the entry sound");
        h.confirm(3);
        h.tick();
        home(h, level);
        const auto now = h.engine->player(player).value();
        require(now.avatar->seen_credits && now.slots[36] == ItemStack{items::coal, 3}, "inventory and progress preserved");
    }
}

CIRCUIT_TEST("the camera follows a repeat End exit to an End point without a client move") {
    constexpr BlockPos target{248, 81, 8};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool saved : {false, true}) {
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = ns;
        auto& inv = state.players.emplace_back();
        inv.player = player;
        auto& a = inv.avatar.emplace();
        a.position = {100.5, 49, .5};
        a.dimension = end_world;
        a.seen_credits = true;
        a.respawn = RespawnPoint{end_world, target, 60, true};
        a.portal.end_entry = saved;
        Host h(version, portal_rules, &state);
        h.join();
        h.tick();
        if (!saved) {
            h.queue.admit(place(block_of(a.position), registry_block("end_portal")), end_world).value();
            h.tick();
            require(h.engine->player(player)->avatar->portal.end_entry, "exit pending");
            h.tick();
        }
        const auto arrived = h.engine->player(player)->avatar.value();
        const auto* p = h.sessions.find(h.id);
        require(arrived.position == Vec3{248.5, 81.1, 8.5} && arrived.portal.cooldown == 10 &&
                p && p->position == arrived.position && p->yaw == arrived.yaw && p->awaiting_position,
                "the camera follows the same-level landing and asks for confirmation");
        h.confirm(2);
        h.tick();
        home(h, end_world);
        require(!h.sessions.find(h.id)->awaiting_position, "one correction");
    }
}

net::ConnId minimal(Host& h) {
    auto peer = h.network.connect(h.bundle.protocol);
    net::JoinRequest request{peer, {protocol::Uuid{player.hi, player.lo}.text(), "Alice", false, {}}, "en_us", 2};
    request.registry_layout = net::RegistryLayout::minimal;
    h.network.admit(std::move(request));
    return peer->id();
}

CIRCUIT_TEST("the fallback Overworld type has local ID zero on login and respawn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
        for (auto& r : data->registries)
            if (r.registry == "minecraft:dimension_type") std::swap(r.entries.at(0), r.entries.at(1));
        Host h(version, portal_rules, nullptr, 0, false, data);
        h.id = minimal(h);
        h.confirm(1);
        h.tick();
        auto j = info(h, level);
        require(h.selected({h.packet("login")}) == std::vector<Bytes>{h.wire.join_game(j)}, "local Overworld on arrival");
        h.tick({PlayerHurt{player, 1000, static_cast<std::uint8_t>(gameplay::Harm::kill)}});
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        j.last_death = server::Wire::JoinGame::DeathLocation{level, {0, 0, 0}};
        require(h.selected({h.packet("respawn")}) == std::vector<Bytes>{h.wire.respawn(j)}, "same table after death");
    }
}

CIRCUIT_TEST("a minimal registry cannot enter the End or displace a player already there") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1);
        h.id = minimal(h);
        h.confirm(1);
        h.tick();
        h.tick({place({}, registry_block("end_portal"))});
        h.tick();
        require(h.engine->player(player)->avatar->dimension == end_world && !h.sessions.find(h.id) &&
                h.network.delivered(h.id).kicked && h.selected({h.packet("respawn")}).empty(),
                "preserve the crossing without sending an unknown dimension type");
        h.tick();
        const auto away = h.engine->dump();
        require(away.level(end_world).presences.empty() && std::ranges::none_of(away.tickets, [](const auto& t) {
                    return t.type == TicketType::player_loading || t.type == TicketType::player_simulation;
                }), "release the old session");
        h.join();
        h.tick();
        home(h, end_world);
        const auto next = h.sessions.next_ticket();
        const auto duplicate = minimal(h);
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto& rejected = h.network.delivered(duplicate);
        require(rejected.kicked && rejected.frames.empty() && !h.queue.size() && h.sessions.next_ticket() == next &&
                h.sessions.find(h.id) && !h.network.delivered(h.id).kicked, "refuse before displacing the standard peer");
    }
}

CIRCUIT_TEST("saved dimension, cooldown, death location and player inputs survive a live reconnect") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto d : {level, underworld, end_world}) {
            WorldDump s;
            s.next_entity_id = 1;
            s.entity_namespace = ns;
            auto& inv = s.players.emplace_back();
            inv.player = player;
            auto& a = inv.avatar.emplace();
            a.position = {-16.5, 66, 16.5};
            a.dimension = d;
            a.portal.cooldown = 8;
            a.last_death = DeathLocation{end_world, {4, 50, -7}};
            Host h(version, portal_rules, &s);
            h.join();
            h.tick();
            home(h, d);
            auto j = info(h, d, 8);
            j.last_death = server::Wire::JoinGame::DeathLocation{end_world, {4, 50, -7}};
            require(h.selected({h.packet("login"), h.packet("respawn")}) ==
                        std::vector<Bytes>{h.wire.join_game(j)}, "restored world in the initial login");
            h.input(h.play("move_player_pos_rot").f64(-17.5).f64(66).f64(16.5).f32(23).f32(7).u8(0).take());
            h.input(h.play("set_carried_item").i16(2).take());
            h.tick();
            auto body = h.engine->player(player)->avatar.value();
            require(body.held == 2 && body.position.x == -17.5 && body.yaw == 23 && body.pitch == 7,
                    "movement and held slot were admitted in that level");
            h.network.leave(h.id);
            h.tick();
            const auto last = h.engine->dump();
            body.clear_motion(); // movement of the last ticks ends with the session
            require(last.level(d).presences.empty() && last.tickets.empty() && last.players.front().avatar == body,
                    "logout removes both tickets and the presence but keeps the player");
        }
    }
}

CIRCUIT_TEST("same-batch reconnects resume the accepted body after respawn or a level change") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool transfer : {false, true}) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        const auto old = h.id;
        if (transfer) h.command("execute in the_nether run tp @s 0.5 64 0.5");
        else {
            h.tick({PlayerHurt{player, 1000, static_cast<std::uint8_t>(gameplay::Harm::kill)}});
            h.input(h.play("client_command").varint(0).take());
            h.network.leave(old);
        }
        h.join();
        h.tick();
        h.tick();
        const auto destination = transfer ? underworld : level;
        home(h, destination);
        const auto state = h.engine->dump();
        const auto& active = state.level(destination).presences;
        require(!h.sessions.find(old) && h.sessions.size() == 1 && active.size() == 1 && active.front().player == player &&
                active.front().position == h.sessions.find(h.id)->position && !h.engine->player(player)->avatar->living.dead,
                "the new connection has exactly one active body at its camera");
        if (transfer)
            require(h.network.delivered(old).kicked == "translate:multiplayer.disconnect.duplicate_login" &&
                    state.overworld().presences.empty() &&
                    h.selected({h.packet("login"), h.packet("respawn")}) == std::vector<Bytes>{h.wire.join_game(info(h, underworld))},
                    "only the old generation leaves and the new one starts in the committed dimension");
    }
}

CIRCUIT_TEST("leaving before the previous body's verdict cancels a delayed login") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick();
        h.tick({PlayerHurt{player, 1000, static_cast<std::uint8_t>(gameplay::Harm::kill)}});
        h.input(h.play("client_command").varint(0).take());
        h.network.leave(h.id);
        const auto next = h.sessions.next_ticket();
        h.join();
        h.sessions.process(h.network, h.out, *h.engine);
        h.network.leave(h.id);
        h.tick();
        h.tick();
        const auto away = h.engine->dump();
        require(!h.sessions.size() && h.sessions.next_ticket() == next && away.tickets.empty() &&
                away.overworld().presences.empty() && !h.engine->player(player)->avatar->living.dead,
                "the respawn stands and the interrupted login leaves no tickets or presence");
    }
}

CIRCUIT_TEST("reconnecting in the credits can acknowledge the pending return without reviving an End presence") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        WorldDump s;
        s.next_entity_id = 1;
        s.entity_namespace = ns;
        auto& inv = s.players.emplace_back();
        inv.player = player;
        auto& a = inv.avatar.emplace();
        a.position = {100.5, 49, .5};
        a.dimension = end_world;
        a.awaiting_credits = true;
        Host h(version, portal_rules, &s);
        h.join();
        h.tick();
        require(h.sessions.find(h.id) && h.engine->dump().level(end_world).presences.empty(),
                "a saved, absent player can reconnect");
        const auto events = h.selected({h.packet("game_event")});
        require(std::ranges::count(events, h.wire.win_game()) == 1, "resume the interrupted screen once");
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        h.tick();
        home(h, level);
        require(h.engine->player(player)->avatar->seen_credits, "acknowledged after reconnect");
    }
}

CIRCUIT_TEST("a cold cross-level point loads before a single respawn and survives the next login") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0);
        h.join();
        h.tick();
        const BlockPos target{114, 80, -142};
        const Vec3 feet{114.5, 80.1, -141.5};
        h.queue.admit(SetPlayerSpawn{player, target, -170}, underworld).value();
        h.tick({PlayerHurt{player, 1000, static_cast<std::uint8_t>(gameplay::Harm::kill)}});
        const auto dead = h.engine->player(player)->avatar.value();
        require(dead.living.dead && dead.respawn && dead.respawn->dimension == underworld &&
                !h.engine->block(underworld, target), "not yet loaded");
        const auto packets = std::vector{h.packet("respawn"), h.packet("player_position")};
        h.selected(packets);
        const auto ask = [&] { h.input(h.play("client_command").varint(0).take()); };
        ask();
        ask();
        h.tick();
        require(h.engine->player(player)->avatar->living.dead && h.engine->block(underworld, target) &&
                h.selected(packets).empty(), "one load pass without a premature fallback");
        ask();
        h.tick();
        auto j = info(h, underworld);
        j.last_death = server::Wire::JoinGame::DeathLocation{level, {0, 0, 0}};
        require(h.selected(packets) == std::vector<Bytes>{h.wire.respawn(j), h.wire.player_position(2, feet, -170, 0)},
                "exactly one accepted respawn in the other dimension");
        h.confirm(2);
        for (int i = 0; i < 7; ++i) h.tick();
        home(h, underworld);
        const auto saved = h.engine->dump();
        require(std::ranges::none_of(saved.tickets, [](auto t) { return t.type == TicketType::post_teleport; }),
                "temporary landing ticket expired");
        Host recovered(id, portal_rules, &saved);
        recovered.join();
        recovered.tick();
        const auto a = recovered.engine->player(player)->avatar.value();
        require(a.respawn == dead.respawn && a.dimension == underworld && a.position == feet && a.yaw == -170,
                "rejoin uses the new body and preserves its point");
    }
}

CIRCUIT_TEST("a forced point on a charged anchor waits for the landing column across the chunk edge") {
    constexpr BlockPos target{8, 81, 0}, north{8, 80, -1};
    const auto charged = registry_block("respawn_anchor", {{"charges", "2"}});
    const auto used = registry_block("respawn_anchor", {{"charges", "1"}});
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.queue.admit(ticket(7, {}, 0), underworld).value();
        h.tick();
        h.queue.admit(place(target, charged), underworld).value();
        h.queue.admit(place(north, blocks::stone()), underworld).value();
        h.queue.admit(SetPlayerSpawn{player, target, 0}, underworld).value();
        h.tick();
        h.queue.admit(RemoveTicket{7}, underworld).value();
        h.queue.admit(ticket(8, {0, 2}, 0), underworld).value();
        h.tick({PlayerHurt{player, 1000, static_cast<std::uint8_t>(gameplay::Harm::kill)}});
        require(h.engine->block(underworld, target) == charged && !h.engine->block(underworld, north),
                "only the anchor column is in reach");
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        require(h.engine->player(player)->avatar->living.dead && h.engine->block(underworld, target) == charged &&
                h.engine->block(underworld, north) == blocks::stone(), "load before spending a charge");
        h.tick();
        const auto a = h.engine->player(player)->avatar.value();
        require(!a.living.dead && a.dimension == underworld && a.position == Vec3{8.5, 81, -.5} &&
                h.engine->block(underworld, target) == used, "one reply and one charge for the north landing");
        h.confirm(2);
        h.tick();
        home(h, underworld);
    }
}

CIRCUIT_TEST("cross-level respawn restores stable Overworld rain and thunder") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host seed(version, portal_rules);
        auto state = seed.engine->dump();
        state.weather.raining = state.weather.thundering = true;
        state.weather.rain_time = state.weather.thunder_time = 600;
        state.weather.rain_level = state.weather.thunder_level = 1.f;
        Host h(version, portal_rules, &state, 0, true);
        h.join();
        h.tick();
        h.command("execute in the_nether run tp @s 0.5 64 0.5");
        h.tick();
        h.confirm(2);
        h.queue.admit(PlayerHurt{player, 1000, static_cast<std::uint8_t>(gameplay::Harm::kill)}, underworld).value();
        h.tick();
        require(h.sessions.find(h.id)->dimension == underworld && h.engine->player(player)->avatar->living.dead,
                "death in the Nether");
        h.selected({});
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        h.tick();
        require(h.sessions.find(h.id)->dimension == level && !h.engine->player(player)->avatar->living.dead,
                "back in the Overworld");
        const auto events = h.selected({h.packet("game_event")});
        for (const auto& event : {h.wire.game_event(1, 0), h.wire.game_event(7, 1), h.wire.game_event(8, 1)})
            require(std::ranges::count(events, event) == 1, "the destination weather arrives once without a level change in intensity");
    }
}

CIRCUIT_TEST("respawning in the same chunk removes and shows the orbs of the player's death again") {
    // Both official servers (orb-data). Stay in range but out of pickup reach.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick();
        h.tick({SetPlayerSpawn{player, {7, 0, 0}, 0}, ChangeExperience{player, 3, true}});
        h.selected({});
        h.tick({PlayerHurt{player, 1000, static_cast<std::uint8_t>(gameplay::Harm::kill)}});
        const auto add = h.packet(h.bundle.protocol == 769 ? "add_experience_orb" : "add_entity");
        const auto remove = h.packet("remove_entities");
        std::vector<int> orbs;
        for (const auto& frame : h.selected({add})) {
            auto packet = protocol::open_packet(frame).value();
            orbs.push_back(packet.fields.varint().value());
        }
        require(orbs.size() == 3, "three orbs from three levels");
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        h.confirm(2);
        h.tick();
        std::vector<int> removed;
        unsigned shown{};
        for (const auto& frame : h.selected({remove, add})) {
            auto packet = protocol::open_packet(frame).value();
            if (packet.id == remove) {
                for (auto n = packet.fields.varint().value(); n > 0; --n)
                    removed.push_back(packet.fields.varint().value());
            } else ++shown;
        }
        require(std::ranges::is_permutation(removed, orbs) && shown == orbs.size(),
                "remove each old orb and introduce the survivors once");
        require(h.engine->dump().overworld().entities.size() == orbs.size(), "no new drops");
    }
}

CIRCUIT_TEST("an obstructed forced point is cleared and reports its disappearance before the fallback") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules);
        h.join();
        h.tick();
        const BlockPos target{-7, 0, 3};
        h.tick({SetPlayerSpawn{player, target, 90}, place({-7, 1, 3}, blocks::stone()),
                PlayerHurt{player, 1000, static_cast<std::uint8_t>(gameplay::Harm::kill)}});
        const auto packets = std::vector{h.packet("game_event"), h.packet("respawn"), h.packet("player_position")};
        h.selected(packets);
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        const auto result = h.selected(packets);
        const auto a = h.engine->player(player)->avatar.value();
        require(!a.respawn && !a.living.dead && a.position == spawn && a.dimension == level, "fallback");
        require(result.size() >= 3 && result.front() == h.wire.game_event(0, 0) &&
                protocol::open_packet(result[1])->id == h.packet("respawn") &&
                result[2] == h.wire.player_position(2, spawn, 0, 0), "the warning precedes respawn");
    }
}


CIRCUIT_TEST("a bed foot sends its owner one normal binding message and a daytime overlay on each click") {
    constexpr BlockPos foot{1, 0, 1}, head{1, 0, 2};
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick();
        h.tick({place(foot, registry_block("red_bed", {{"facing", "south"}, {"part", "foot"}})),
                place(head, registry_block("red_bed", {{"facing", "south"}, {"part", "head"}}))});
        h.selected({});
        const auto click = [&](BlockPos at, int seq) {
            h.input(h.play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(1).f32(.5f).f32(.5625f).f32(.5f)
                      .boolean(false).boolean(false).varint(seq).take());
            h.tick();
            return h.selected({h.packet("system_chat")});
        };
        const auto chat = [&](std::string key, bool overlay) {
            auto tag = protocol::nbt::Tag::compound();
            tag.set("translate", protocol::nbt::Tag::string(std::move(key)));
            return h.wire.system_chat(tag, overlay);
        };
        const auto bound = chat("block.minecraft.set_spawn", false);
        const auto day = chat("block.minecraft.bed.no_sleep", true);
        require(click(foot, 1) == std::vector<Bytes>{bound, day}, "binding followed by HUD feedback");
        const auto spawn_point = h.engine->player(player)->avatar->respawn;
        require(spawn_point && spawn_point->position == head && !spawn_point->forced, "the point is the pillow");
        require(click(head, 2) == std::vector<Bytes>{day}, "reusing the same bed is not a new binding");
        h.tick({place({1, 1, 1}, blocks::stone())});
        require(click(head, 3) == std::vector<Bytes>{chat("block.minecraft.bed.obstructed", true)} &&
                h.engine->player(player)->avatar->respawn == spawn_point, "blocked foot leaves the point intact");
    }
}


CIRCUIT_TEST("bed occupancy, progress and wake input use both observed protocol shapes") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{1, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        constexpr BlockPos foot{1, 0, 1}, head{1, 0, 2};
        h.tick({SetGameRule{"doDaylightCycle", 0}, SetDayTime{18000},
                place(foot, registry_block("red_bed", {{"facing", "south"}, {"part", "foot"}})),
                place(head, registry_block("red_bed", {{"facing", "south"}, {"part", "head"}}))});
        const auto progress = [&](int n) {
            using namespace protocol::nbt;
            auto t = Tag::compound();
            if (h.bundle.protocol == 769) t.set("with", Tag::int_array({n, 2}));
            else {
                auto pair = Tag::list(TagType::int_);
                pair.push(Tag::int_(n));
                pair.push(Tag::int_(2));
                t.set("with", std::move(pair));
            }
            t.set("translate", Tag::string("sleep.players_sleeping"));
            return h.wire.system_chat(t, true);
        };
        const auto metadata = [&](bool sleeping) {
            auto packet = protocol::Writer{};
            packet.varint(h.packet("set_entity_data")).varint(1).u8(6).varint(21).varint(sleeping ? 2 : 0)
                  .u8(14).varint(11).boolean(sleeping);
            if (sleeping) packet.position({1, 0, 2});
            return packet.u8(255).take();
        };
        std::size_t offset{};
        const std::vector<int> changes{h.packet("system_chat"), h.packet("animate"), h.packet("set_entity_data"),
                                       h.packet("player_position")};
        h.selected({});
        h.selected(bob, offset, {});
        h.input(h.play("use_item_on").varint(0).position({1, 0, 1}).varint(1).f32(.5f).f32(.5625f).f32(.5f)
                 .boolean(false).boolean(false).varint(1).take());
        h.tick();
        auto bound = protocol::nbt::Tag::compound();
        bound.set("translate", protocol::nbt::Tag::string("block.minecraft.set_spawn"));
        require(h.selected(changes) == std::vector<Bytes>{h.wire.system_chat(bound), progress(1), h.wire.animate(1, 0),
                    metadata(true), h.wire.player_position(2, {1.5, .6875, 2.5}, 0, 0)}, "bound, counted and sleeping");
        require(h.selected(bob, offset, changes) == std::vector<Bytes>{progress(1), h.wire.animate(1, 0), metadata(true)},
                "the observer sees the pillow but receives no personal point");
        h.confirm(2);
        h.tick();
        require(h.selected(changes).empty(), "no repeated metadata on confirmation");
        h.input(h.play("player_command").varint(1).varint(h.bundle.protocol == 769 ? 2 : 0).varint(0).take());
        h.tick();
        const auto a = h.engine->player(player)->avatar.value();
        require(!a.sleeping_at && a.sleep_timer == 101 && h.sessions.find(h.id)->position == a.position,
                "the camera returns to the active body");
        require(h.selected(changes) == std::vector<Bytes>{h.wire.animate(1, 2), progress(0),
                    h.wire.player_position(3, a.position, a.yaw, a.pitch), metadata(false)}, "manual wake and clear");
        require(h.selected(bob, offset, changes) == std::vector<Bytes>{h.wire.animate(1, 2), progress(0), metadata(false)},
                "observers clear the same player");
    }
}

CIRCUIT_TEST("a teleport waking a sleeper keeps one position and its original confirmation") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto to : {level, underworld}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        h.tick();
        h.tick({SetGameRule{"doDaylightCycle", 0}, SetDayTime{18000},
                place({1, 0, 1}, registry_block("red_bed", {{"facing", "south"}, {"part", "foot"}})),
                place({1, 0, 2}, registry_block("red_bed", {{"facing", "south"}, {"part", "head"}}))});
        h.input(h.play("use_item_on").varint(0).position({1, 0, 1}).varint(1).f32(.5f).f32(.5625f).f32(.5f)
                 .boolean(false).boolean(false).varint(1).take());
        h.tick();
        h.confirm(2);
        h.tick();
        require(h.engine->player(player)->avatar->sleeping_at.has_value(), "asleep before the transfer");
        h.selected({});
        if (to == level) h.tick({PlayerTransport{player, PlayerTransport::Mode::teleport, {3.5, 0, 3.5}, 20, 10, 5}});
        else {
            h.command("execute in the_nether run tp @s 0.5 64 0.5 20 10");
            h.tick();
        }
        const auto packet = to == level ? h.wire.player_position(3, {2, 0, 1}, 20, 10, 165)
                                        : h.wire.player_position(3, {.5, 64, .5}, 20, 10);
        require(!h.engine->player(player)->avatar->sleeping_at &&
                h.selected({h.packet("player_position")}) == std::vector<Bytes>{packet}, "only the teleport moves the camera");
        h.confirm(3);
        h.tick();
        home(h, to);
        require(!h.sessions.find(h.id)->awaiting_position, "one confirmation unlocks movement");
    }
}

CIRCUIT_TEST("a respawn blast publishes the centered cause and the versioned death link before its own push") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {}).value());
        Host h(id, portal_rules, nullptr, 0, false, data);
        h.join();
        h.tick({SetDifficulty{2}, SetGameRule{"keepInventory", 1}});
        const auto n = h.sessions.find(h.id)->number;
        h.tick({place({3, 0, 0}, registry_block("respawn_anchor", {{"charges", "1"}}))});
        h.selected({});
        h.input(h.play("use_item_on").varint(0).position({3, 0, 0}).varint(1).f32(.5f).f32(.5f).f32(.5f)
                  .boolean(false).boolean(false).varint(1).take());
        h.tick();
        const auto out = h.selected({h.packet("damage_event"), h.packet("player_combat_kill"), h.packet("explode")});
        const Vec3 origin{3.5, 0.5, 0.5};
        require(out.size() == 3 && out[0] == h.wire.damage_event(n, 1, -1, -1, origin) &&
                out[2] == h.wire.explosion(origin, Vec3{-0.6519122912572658, 0.24338058977223262, 0}),
                "cause, one death and the player's own impulse");
        const std::string_view message(reinterpret_cast<const char*>(out[1].data()), out[1].size());
        require(message.contains("death.attack.badRespawnPoint.message") && message.contains("death.attack.badRespawnPoint.link") &&
                message.contains("MCPE-28723") && message.contains(h.bundle.protocol == 769 ? "clickEvent" : "click_event") &&
                message.contains(h.bundle.protocol == 769 ? "hoverEvent" : "hover_event"), "protocol-specific death notice");
    }
}
} // namespace
