// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "presence.hpp"
#include "../../src/server/access.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("the optional spectate declaration retains both complete player command graphs") {
    constexpr std::string_view hashes[2][4] = {
        {
            "7602603feeef3e9039bc4187ca9f57b201e415a647737f348c8fe11ef68c194c",
            "1bc09e7d327c51a6004cc9299314ea914fdd3a6773243594ff0dddf5177dcc00",
            "8d905f1ff3901de454edbdd65f329102fbd3fe2da1ea8b52294c74ed615dcc94",
            "c5527795f1a0b3fcc171d871ebed85ce78d2c53a16b909d2ef2e33d614f061a3"
        }, {
            "0726d437b35d62b228a9eb0173601fdbc015a4b7db8d7d8a514697b1d247645d",
            "befd5868aa6263e16bfc9c46dbc51568b83970965d39a29800e7684cef0a4a5c",
            "a4f1f7f888633049ef59380f948756119bbc613bf48ee9356ee80a373a9d9a94",
            "a6f536d6a70ced7740dbc0095b74a749d3ee70d04041bc048f75b987a7380e2b"
        }
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
                const auto hidden = view::operator_menu(bundle, level, true, true, {.effects = true, .spawnpoint = true});
                const auto menu = view::operator_menu(bundle, level, true, true,
                    {.effects = true, .spawnpoint = true, .recipes = true, .spectate = true});
                require(!spectate_commands(*hidden.help) && spectate_commands(*menu.help) &&
                        command_usage(*menu.help, "spectate bob") && !command_usage(*hidden.help, "spectate"),
                        "spectate help only when declared");
                require(storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][2 * (rules == portal_rules) + level.has_value()],
                        "both editions, with and without difficulty and v15 declarations");
            }
        }
    }
}

struct Spectators {
    Host h;
    view::Sessions sessions;
    std::array<net::ConnId, 3> peers{};
    std::array<std::size_t, 3> read{};
    static constexpr std::array ids{"40f5db53-a47a-33ee-b1f6-db0e20deded4", "8e289159-2034-3a16-96b9-9fa637848b3b",
                                    "f88bed65-b990-367d-b3e9-47d677a8dda4"};
    static constexpr std::array names{"alice", "bob", "carol"};

    Spectators(const char* version, bool authorized = true, bool enabled = true, bool verified = false)
        : h(version, portal_rules), sessions(h.bundle, [&] {
            view::Sessions::Config config{20, 2, 1, 64, 1000, [](const net::Identity& who) {
                return Vec3{who.name == "alice" ? 8.5 : who.name == "bob" ? 9.5 : 5.5, -60, 6.5};
            }};
            const auto menu = view::operator_menu(h.bundle, 2, true, true, {.spectate = enabled});
            config.allow_local_commands = authorized;
            config.local_command_tree = h.out.share(menu.packet);
            config.command_help = menu.help;
            return config;
        }(), h.queue) {
        sessions.restore(h.engine->dump());
        for (unsigned i = 0; i < peers.size(); ++i) {
            auto connection = h.network.connect(h.bundle.protocol);
            peers[i] = connection->id();
            net::JoinRequest request{connection, {ids[i], names[i], verified && i == 1, {}}, "en_us", 2, 127, 1};
            h.network.admit(std::move(request));
            h.network.receive(peers[i], h.play("accept_teleportation").varint(1).take());
        }
        h.id = peers[0];
        sessions.process(h.network, h.out, *h.engine);
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
        for (unsigned i = 0; i < peers.size(); ++i) h.selected(peers[i], read[i], {});
    }

    void pump() {
        sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
    }
    void advance() {
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
    }
    std::vector<Bytes> take(unsigned i) {
        return h.selected(peers[i], read[i],
                          {h.packet("player_position"), h.packet("set_camera"), h.packet("system_chat")});
    }
    void ready() {
        h.command("gamemode spectator");
        pump();
        advance();
        for (unsigned i = 0; i < peers.size(); ++i) take(i);
    }
    std::array<std::int32_t, 3> next{2, 2, 2};

    // Compare packet bodies in order on each connection. Verify the local
    // teleport sequence and player numbers before remapping those two fields
    // to a constant nonce and join ordinal for the independent transcripts.
    void record(protocol::Writer& dst, std::string_view command, unsigned sender = 0) {
        h.network.receive(peers[sender], h.play("chat_command").string(command, 32767).take());
        pump();
        const bool setup = command.starts_with("gamemode");
        if (setup) advance();
        for (unsigned i = 0; i < peers.size(); ++i) {
            auto packets = take(i);
            if (setup) continue;
            dst.i32(static_cast<std::int32_t>(packets.size()));
            for (auto& packet : packets) {
                const auto id = protocol::open_packet(packet)->id;
                if (id == h.packet("player_position")) {
                    const auto& p = *sessions.find(peers[i]);
                    const auto nonce = next[i]++;
                    require(packet == h.wire.player_position(nonce, p.position, p.yaw, p.pitch), "position nonce and coordinates");
                    packet = h.wire.player_position(1, p.position, p.yaw, p.pitch);
                    h.network.receive(peers[i], h.play("accept_teleportation").varint(nonce).take());
                } else if (id == h.packet("set_camera")) {
                    unsigned subject = 0;
                    while (subject < peers.size() && packet != h.wire.set_camera(sessions.find(peers[subject])->number))
                        ++subject;
                    require(subject < peers.size(), "camera uses a currently joined player");
                    packet = h.wire.set_camera(static_cast<std::int32_t>(subject + 1));
                }
                dst.string(storage::sha256_hex(packet));
            }
        }
    }
};

CIRCUIT_TEST("spectate switches confirmed views and replies to the source in both three-player command streams") {
    constexpr std::string_view inputs[]{
        "spectate",
        "spectate bob",
        "spectate alice",
        "spectate bob alice",
        "spectate bob bob",
        "spectate Missing",
        "spectate @a",
        "spectate bob @a",
        "spectate bob alice other",
        "gamemode spectator",
        "spectate",
        "spectate @s",
        "spectate bob",
        "spectate BOB",
        "spectate carol",
        "spectate alice",
        "spectate nobody",
        "spectate",
        "spectate",
        "spectate @a[name=bob,limit=1] alice",
        "spectate",
        "gamemode spectator bob",
        "spectate carol bob",
        "spectate carol BOB",
        "spectate alice bob",
        "spectate carol bob",
        "spectate bob Missing"
    };
    constexpr std::string_view live[]{
        "7d19fa99a2761bd2432d5edf243e53750ee12093705b13c3b3abc884a6d151f8",
        "7e8c4402b52bd73d7d81b388e77ee3ad34d093faaf276bf387c6c017d72254e5"
    };
    constexpr std::string_view denied[]{
        "d249af930ba73e00a77c58fdfa19299d08ad6ccb71a9da95909c57b01f8765c2",
        "d9d56bf0bf9d24949a4d22bff8456198235b677b3d9196e37ca8fa8623827d43"
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Spectators test(version);
        protocol::Writer result;
        for (auto input : inputs) test.record(result, input);
        require(storage::sha256_hex(result.take()) == live[test.h.bundle.protocol == 772],
                "exact positions, cameras and feedback for implicit and explicit spectators");
        Spectators guest(version, false);
        protocol::Writer error;
        guest.record(error, "spectate alice", 1);
        guest.record(error, "recipe give @s oak_planks", 1);
        guest.record(error, "recipe take @a *", 1);
        require(storage::sha256_hex(error.take()) == denied[test.h.bundle.protocol == 772],
                "unknown roots without authority");
    }
}

CIRCUIT_TEST("spectate never redirects an unverified view through a stale target or an unconfirmed position") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool enabled : {false, true}) {
            Spectators test(version, true, enabled, true);
            test.ready();
            test.h.command("spectate bob");
            test.pump();
            const auto first = test.take(0);
            require(first.size() == (enabled ? 1 : 0) &&
                    (!enabled || protocol::open_packet(first[0])->id == test.h.packet("system_chat")),
                    "unavailable menu or a target outside the offline roster");
            require(test.take(1).empty() && test.take(2).empty(), "no redirected target packets");
        }
        Spectators test(version);
        test.ready();
        test.h.command("spectate bob");
        test.h.command("spectate carol");
        test.pump();
        const auto attached = test.take(0);
        const auto viewer = test.peers.front();
        require(attached.size() == 3 && test.sessions.find(viewer)->position == test.sessions.find(test.peers[1])->position,
                "second camera cannot replace an unconfirmed position");
        test.h.input(test.h.play("accept_teleportation").varint(2).take());
        test.pump();
        test.h.network.leave(test.peers[1]);
        test.pump();
        test.advance();
        const auto frames = test.take(0);
        const auto own = test.h.wire.set_camera(test.sessions.find(viewer)->number);
        require(std::ranges::count(frames, own) == 1, "leave restores the spectator's camera once");
        test.advance();
        require(std::ranges::count(test.take(0), own) == 0, "detachment is final");
    }
}
CIRCUIT_TEST("a spectator follows the nearest visible animal and forgets its retired network number") {
    constexpr std::string_view digest[]{"685ed34eb4b073383e704dd353e827d906ab14a6c46ac0eca9c22760a0745a99",
                                        "3552b3c40568ff259a0011be572253deffa3747d08c52e4e631b679610a5a68f"};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Spectators test(version);
        auto& h = test.h;
        h.command("gamemode spectator bob");
        test.pump();
        h.queue.admit(SpawnAnimal{AnimalSpecies::cow, {14.5, -60, 6.5}}).value();
        h.queue.admit(SpawnAnimal{AnimalSpecies::cow, {10.5, -60, 6.5}}).value();
        test.advance();
        const auto viewer = test.peers[1];
        const auto target = h.engine->entity(DimensionId::overworld, {2}).value();
        const protocol::Uuid uuid{target.uuid.high, target.uuid.low};
        std::int32_t number{};
        for (const auto& packet : h.selected(viewer, test.read[1], {h.packet("add_entity")})) {
            auto fields = protocol::open_packet(packet).value().fields;
            const auto id = fields.varint().value();
            if (fields.uuid().value() == uuid) number = id;
        }
        require(number > 0 && uuid != protocol::Uuid{}, "second cow tracked with its persistent identity");
        test.take(0);
        test.take(2);
        for (const auto invalid : {"@e[type=cow,limit=1]", "@e[type=cow,sort=nearest,limit=2]",
                                   "@e[type=cow,sort=nearest,limit=1,foo=1]", "@e[type=item,sort=nearest,limit=1]"}) {
            h.command(std::string("spectate ") + invalid + " bob");
            test.pump();
            require(test.take(1).empty() && !test.take(0).empty(), "unsupported selection sends no camera");
        }

        constexpr auto request = "spectate @e[type=cow,sort=nearest,limit=1] bob";
        h.command(request);
        test.pump();
        require(test.take(1) == std::vector{h.wire.player_position(2, target.position, 0, 0),
                                            h.wire.set_camera(number)} && test.take(2).empty(), "nearest tracked cow");
        const auto message = test.take(0);
        require(message.size() == 1, "reply only to caller");
        // Validate the runtime UUID in both representations before normalizing
        // it for comparison with the name and hover data from each capture.
        auto normalized = message.front();
        const auto replace = [&](const auto& bytes, const auto& canonical) {
            const auto match = std::ranges::search(normalized, bytes);
            require(!match.empty() && match.size() == canonical.size(), "entity identity missing");
            std::ranges::copy(canonical, match.begin());
        };
        replace(protocol::as_bytes(uuid.text()), protocol::as_bytes(protocol::Uuid{}.text()));
        replace(protocol::Writer().uuid(uuid).bytes(), protocol::Writer().uuid({}).bytes());
        require(storage::sha256_hex(normalized) == digest[h.bundle.protocol == 772], "animal hover and insertion");
        h.network.receive(viewer, h.play("accept_teleportation").varint(2).take());
        h.command(request);
        test.pump();
        require(test.take(0) == message && test.take(1).empty(), "repeat returns only success");
        h.queue.admit(RemoveEntity{{2}}).value();
        test.advance();
        const auto own = h.wire.set_camera(test.sessions.find(viewer)->number);
        const auto result = test.take(1);
        require(std::ranges::count(result, own) == 1, "retirement detaches without selecting the other cow");
        test.advance();
        require(std::ranges::count(test.take(1), own) == 0, "no repeated reset");
    }
}
void prepare_cross(Spectators& test) {
    auto& h = test.h;
    h.command("execute in minecraft:the_nether run tp carol 5.5 99 6.5 45 -15");
    test.pump();
    test.advance();
    h.network.receive(test.peers[2], h.play("accept_teleportation").varint(2).take());
    h.command("gamemode spectator bob");
    test.pump();
    test.advance();
    const auto* target = test.sessions.find(test.peers[2]);
    require(target && target->dimension == DimensionId::the_nether && target->yaw == 45 && target->pitch == -15 &&
            test.sessions.find(test.peers[1])->profile.game_mode == 3, "target is already in the other dimension");
    for (unsigned i = 0; i < test.peers.size(); ++i) test.take(i);
}

CIRCUIT_TEST("a cross-level spectator binds after respawn and before the observed player enters the new view") {
    constexpr std::string_view reply[]{"3191bfa03e827f33045c1918c09882d4d3f60edd9ec597b9c9aff6c5a0b1824a",
                                       "d5dad1495ea3f9a20660fd342f089b27d26bbfddff4ff893c87977b6706483ae"};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Spectators test(version);
        prepare_cross(test);
        auto& h = test.h;
        const auto viewer = test.peers[1];
        const auto& target = *test.sessions.find(test.peers[2]);
        const std::vector filter{h.packet("respawn"), h.packet("player_position"), h.packet("set_camera"), h.packet("add_entity")};
        h.command("spectate carol bob");
        h.command("spectate carol bob");
        for (auto input : {" spectate", "spectate ", "spectate bob"})
            h.network.receive(viewer, h.play("chat_command").string(input).take());
        h.network.receive(test.peers[2], h.play("chat_command").string("spectate").take());
        test.pump();
        require(test.take(0).empty() && h.selected(viewer, test.read[1], filter).empty(), "no speculative camera or reply");
        test.advance();
        const auto packets = h.selected(viewer, test.read[1], filter);
        require(packets.size() == 4 && protocol::open_packet(packets.front())->id == h.packet("respawn") &&
                packets[1] == h.wire.player_position(2, target.position, 0, 0) &&
                packets[2] == h.wire.set_camera(target.number), "one respawn then the viewer's initial look and target camera");
        const auto spawn = protocol::open_packet(packets.back()).value();
        auto fields = spawn.fields;
        require(spawn.id == h.packet("add_entity") && fields.varint().value() == target.number &&
                fields.uuid().value() == target.profile.uuid, "camera and spawn identify the same player");
        const auto first = test.take(0);
        require(first.size() == 1 && storage::sha256_hex(first.front()) == reply[h.bundle.protocol == 772],
                "caller receives exactly the observed success");
        h.network.receive(viewer, h.play("accept_teleportation").varint(2).take());
        h.command("spectate carol bob");
        test.pump();
        require(test.take(0) == first && test.take(1).empty(), "same target stays attached");
        h.command("gamemode survival bob");
        test.pump();
        const auto stop = test.take(1);
        require(stop == std::vector{h.wire.player_position(3, target.position, 45, -15),
                                    h.wire.set_camera(test.sessions.find(viewer)->number)},
                "exit uses the followed angles and restores the viewer after the position");
    }
}

CIRCUIT_TEST("departures, cancellation and rejected transfers cannot leave a pending spectator camera") {
    enum class Action { leave, cancel, transfer, full };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto action : {Action::leave, Action::cancel, Action::transfer, Action::full}) {
            Spectators test(version);
            prepare_cross(test);
            auto& h = test.h;
            const auto viewer = test.peers[1];
            if (action == Action::full) h.queue = CommandQueue(5);
            h.command("spectate carol bob");
            test.pump();
            if (action == Action::leave) h.network.leave(test.peers[2]);
            if (action == Action::transfer) h.command("execute in overworld run tp carol 0 0 0");
            if (action == Action::cancel)
                h.network.receive(viewer, h.play("chat_command").string("spectate").take());
            if (action == Action::full) require(!h.queue.size(), "the transfer cannot partially reserve tickets");
            test.pump();
            test.take(0);
            for (int i = 0; i < 2; ++i) {
                test.advance();
                require(h.selected(viewer, test.read[1], {h.packet("set_camera")}).empty() && test.take(0).empty(),
                        "no late camera or stale success, including the next tick");
            }
        }
    }
}

CIRCUIT_TEST("a camera in transit cannot attach or report to a reused connection slot") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto retired : {0u, 1u, 2u}) {
            Spectators test(version);
            prepare_cross(test);
            auto& h = test.h;
            h.command("spectate carol bob");
            test.pump();
            const auto old = test.peers[retired];
            h.network.leave(old);
            auto peer = h.network.connect(h.bundle.protocol);
            const auto fresh = peer->id();
            require(fresh.slot == old.slot && fresh.generation != old.generation, "same slot but new connection");
            net::JoinRequest request{peer, {test.ids[retired], test.names[retired], false, {}}, "en_us", 2, 127, 1};
            h.network.admit(std::move(request));
            h.network.receive(fresh, h.play("accept_teleportation").varint(1).take());
            test.pump();
            std::size_t read{};
            // The body of the viewer is still on its way: the new connection waits for the tick that settles it.
            const int joins = retired == 1;
            for (int i = 0; i < 2 + joins; ++i) {
                if (i) test.pump();
                test.advance();
                require(bool(test.sessions.find(fresh)) == (i >= joins) &&
                        h.selected(fresh, read, {h.packet("set_camera"), h.packet("system_chat")}).empty(),
                        "no redirected view or private reply on reconnect");
                if (retired != 1) require(h.selected(test.peers[1], test.read[1], {h.packet("set_camera")}).empty(),
                                          "the original viewer cannot acquire a stale subject");
                if (retired != 0) {
                    std::vector<Bytes> expected;
                    const auto announce = [&](bool joined) {
                        expected.push_back(presence(h.wire, server::access::uuid(test.ids[retired]).value(),
                                                    std::string(test.names[retired]), joined));
                    };
                    if (i == 0) announce(false);
                    if (i == joins) announce(true);
                    require(test.take(0) == expected, "only the public departure and return, no stale success");
                }
            }
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
