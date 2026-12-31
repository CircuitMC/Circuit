// SPDX-License-Identifier: AGPL-3.0-only
// Hardcore worlds as both official servers present them.
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
struct Hard {
    const VersionBundle& bundle;
    CommandQueue queue;
    std::unique_ptr<runtime::Engine> engine;
    TickSessions sessions;
    server::Wire wire;
    MemoryNetwork network;
    MemoryOutbox out{network};
    net::ConnId id{};
    std::size_t read{};

    Hard(const char* version, bool hardcore, const WorldBorder& border = {})
        : bundle(**BundleRegistry::select_for_replay(version, portal_rules)), sessions(bundle, [&] {
              view::Sessions::Config config{2, 2, 1, 64, 1000, start};
              config.allow_local_commands = true;
              config.difficulty = 3;
              config.host_rules.hardcore = hardcore;
              config.motd = ""; // the packets of a real server
              return config;
          }(), queue), wire(bundle.protocol) {
        WorldDump initial{};
        initial.next_entity_id = 1;
        initial.entity_namespace = ns;
        initial.difficulty = 3;
        initial.host_rules.hardcore = hardcore;
        initial.border = border;
        runtime::EngineOptions options;
        options.overworld_floor_y = -1;
        engine = runtime::server_engine_factory()(bundle, 7, options, &initial);
        sessions.restore(engine->dump());
        const auto peer = network.connect(bundle.protocol);
        id = peer->id();
        network.admit({peer, {protocol::Uuid{player.hi, player.lo}.text(), "Alice", false, {}}, "en_us", 2, 127, 1});
        send(play("accept_teleportation").varint(1));
        tick();
    }
    protocol::Writer play(std::string_view name) const {
        protocol::Writer writer;
        writer.varint(wire.serverbound(protocol::State::play, name));
        return writer;
    }
    void send(protocol::Writer& writer) { network.receive(id, writer.take()); }
    void send(protocol::Writer&& writer) { network.receive(id, writer.take()); }
    void command(std::string_view text) { send(play("chat_command").string(text, 32767)); }
    void tick(std::vector<CommandBody> extra = {}) {
        sessions.process(network, out, *engine);
        for (auto& body : extra) queue.admit(std::move(body)).value();
        sessions.prepare_tick(*engine);
        engine->advance(queue.drain());
        sessions.publish(*engine, out);
        out.flush();
    }
    std::vector<Bytes> packets(std::string_view name) {
        const auto wanted = wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name);
        std::vector<Bytes> result;
        const auto& frames = network.delivered(id).frames;
        for (auto at = read; at < frames.size(); ++at) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network.threshold());
            decoder.feed(frames.at(at)).value();
            auto body = decoder.next().value().value();
            if (protocol::open_packet(body)->id == wanted) result.push_back(std::move(body));
        }
        return result;
    }
    void skip() { read = network.delivered(id).frames.size(); }
};

CIRCUIT_TEST("the login packet names a hardcore world") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"})
        for (const bool hardcore : {false, true}) {
            Hard h(version, hardcore);
            const auto login = h.packets("login");
            require(login.size() == 1, "one login");
            auto fields = protocol::open_packet(login.front())->fields;
            (void)fields.i32().value();
            require(fields.boolean().value() == hardcore, "the flag after the entity number");
        }
}

CIRCUIT_TEST("the world border arrives with the login") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        WorldBorder border;
        border.x = 3.5;
        border.rest(50);
        border.warning_blocks = 7;
        Hard h(version, false, border);
        require(h.packets("initialize_border") == std::vector<Bytes>{h.wire.initialize_border(border)}, "as the world has it");
    }
}

CIRCUIT_TEST("a hardcore world confirms another difficulty and stays hard") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Hard h(version, true);
        h.skip();
        h.command("difficulty peaceful");
        h.tick();
        require(h.packets("system_chat").size() == 1 && h.packets("change_difficulty").empty() &&
                h.engine->dump().difficulty == 3, "only an answer");
    }
}

CIRCUIT_TEST("a player who died in a hardcore world returns as a spectator") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"})
        for (const bool hardcore : {false, true}) {
            Hard h(version, hardcore);
            h.tick({PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}});
            h.skip();
            h.send(h.play("client_command").varint(0));
            h.tick();
            h.tick();
            const auto modes = h.packets("game_event");
            const auto spectator = std::ranges::count(modes, h.wire.game_event(3, 3));
            const auto returned = h.packets("respawn");
            require(returned.size() == 1 && spectator == hardcore, "the change follows the return");
            const auto body = h.engine->player(player)->avatar.value();
            require(!body.living.dead && body.game_mode == (hardcore ? 3 : 0), "the mode of the body");
            const auto rules = h.engine->dump().game_rules;
            require((gameplay::game_rule_value(h.bundle, rules, "spectatorsGenerateChunks") == 0) == hardcore, "spectators load no chunks");
        }
}

CIRCUIT_TEST("creative flight on respawn follows the new body's mode") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) for (const bool hardcore : {false, true}) {
        Hard h(version, hardcore);
        h.tick({PlayerMode{player, 3}});
        h.tick({PlayerMode{player, 1}});
        require(h.engine->player(player)->profile.flying, "flight retained on leaving spectator mode");
        h.tick({PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}});
        h.skip();
        h.send(h.play("client_command").varint(0));
        h.tick();
        const auto inv = h.engine->player(player).value();
        require(!inv.avatar->living.dead && inv.avatar->game_mode == (hardcore ? 3 : 1) &&
                inv.valid_profile() && inv.profile.flying == !hardcore, "only creative stores the flight flag");
        const auto abilities = h.packets("player_abilities");
        require(!abilities.empty() && abilities.back() == h.wire.player_abilities(hardcore ? 7 : 0x0f, .05f, .1f),
                "spectator has implicit flight and creative keeps the stored ability");
    }
}

CIRCUIT_TEST("a full queue only delays the rule that follows a hardcore life") {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        Hard h(version, true);
        h.tick({PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}});
        h.send(h.play("client_command").varint(0));
        h.sessions.process(h.network, h.out, *h.engine);
        h.sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        while (h.queue.can_admit(1)) h.queue.admit(SetDayTime{1000}).value();
        h.sessions.publish(*h.engine, h.out);
        const auto body = h.engine->player(player)->avatar.value();
        const auto loads = [&] { return gameplay::game_rule_value(h.bundle, h.engine->dump().game_rules, "spectatorsGenerateChunks"); };
        require(!body.living.dead && body.game_mode == 3 && loads() == 1, "back as a spectator, without room for the rule");
        h.tick();
        h.tick();
        require(loads() == 0, "spectators load no chunks as soon as there is room");
    }
}

CIRCUIT_TEST("a hardcore world needs the hard setting") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    CommandQueue queue;
    view::Sessions::Config config{2, 2, 1, 64, 1000, start};
    config.difficulty = 2;
    config.host_rules.hardcore = true;
    bool refused = false;
    try {
        view::Sessions sessions(bundle, config, queue);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    require(refused, "normal is refused");
}
} // namespace
} // namespace circuit::test::avatar
