// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../../src/view/sessions.hpp"
#include "../support/check.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include <cmath>
#include <cstdlib>

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;
constexpr PlayerKey alice{1, 5};
constexpr Vec3 center{0.5, -60, 0.5};

struct Directory {
    std::filesystem::path path;
    Directory() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-respawn-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create respawn test world");
        path = name;
    }
    ~Directory() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

struct Session {
    World world;
    view::Sessions players;
    server::Wire wire;
    MemoryNetwork network;
    MemoryOutbox out{network};
    net::ConnId id{};
    std::size_t read{};

    Session(const app::Config& c, const std::shared_ptr<const server::ServerData>& data)
        : world(c, *data, World::Open::play),
          players(c.bundle(), [&] {
              view::Sessions::Config settings{c.players, c.view, c.simulation, 128, world.next_ticket(),
                                              [this](const auto&) { return world.spawn(); }, c.game_mode};
              settings.data = data;
              settings.hashed_seed = world.hashed_seed();
              settings.spawn_angle = world.spawn_angle();
              settings.allow_local_commands = c.allow_local_commands;
              settings.use_spawn_radius = c.player_rules;
              return settings;
          }(), world.commands()), wire(c.bundle().protocol, data->components) {
        players.restore(world.session_state());
        tick(); // Apply startup tickets and disconnect any previous body.
        require(world.spawn() == center, "fixed flat surface");
    }

    void tick() {
        players.process(network, out, world.engine());
        players.prepare_tick(world.engine());
        world.advance();
        players.publish(world.engine(), out);
        out.flush();
    }

    protocol::Writer request(std::string_view name) const {
        protocol::Writer w;
        w.varint(wire.serverbound(protocol::State::play, name));
        return w;
    }

    void command(std::string_view text) {
        network.receive(id, request("chat_command").string(text, 32767).take());
        tick();
    }

    Vec3 join() {
        auto peer = network.connect(wire.protocol());
        id = peer->id();
        network.admit({peer, {protocol::Uuid{alice.hi, alice.lo}.text(), "Alice", false, {}}, "en_us", 2, 127, 1});
        tick();
        return landing(false);
    }

    Vec3 respawn() {
        command("effect give Alice minecraft:instant_damage 1 3");
        require(world.engine().player(alice).value().avatar.value().living.dead, "death before respawn request");
        network.receive(id, request("client_command").varint(0).take());
        tick();
        return landing(true);
    }

    // Read packets by name, independently of unrelated join and respawn traffic.
    Vec3 landing(bool reborn) {
        const auto body = world.engine().player(alice).value().avatar.value();
        require(!body.living.dead && body.dimension == DimensionId::overworld, "live overworld body");
        const auto packet = [&](std::string_view name) {
            return wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name);
        };
        const auto& frames = network.delivered(id).frames;
        std::optional<std::int32_t> teleport;
        bool home = false, respawned = false, identified = false;
        while (read < frames.size()) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network.threshold());
            decoder.feed(frames[read++]).value();
            const auto bytes = decoder.next().value().value();
            protocol::Reader r(bytes);
            const auto type = r.varint().value();
            if (type == packet("login") || type == packet("respawn")) {
                require(!identified, "one spawn information record");
                identified = true;
                respawned = type == packet("respawn");
                if (!respawned) {
                    r.i32().value();
                    r.boolean().value();
                    const auto dimensions = r.varint().value();
                    require(dimensions > 0 && dimensions <= 3, "announced dimensions");
                    for (int i = 0; i < dimensions; ++i) r.string().value();
                    for (int i = 0; i < 3; ++i) r.varint().value();
                    for (int i = 0; i < 3; ++i) r.boolean().value();
                }
                r.varint().value();
                require(r.string().value() == "minecraft:overworld" && r.i64().value() == world.hashed_seed(),
                        "login and respawn carry the active world's seed hash");
            }
            if (type == packet("set_default_spawn_position")) {
                require(bytes == wire.spawn_position({0, -60, 0}, world.spawn_angle()), "the world spawn remains fixed");
                home = true;
            }
            if (type == packet("player_position")) {
                require(!teleport && respawned == reborn, "one position after the expected transition");
                teleport = r.varint().value();
                require(bytes == wire.player_position(*teleport, body.position, 0, 0), "client sees the selected position");
            }
        }
        require(home && teleport && identified && respawned == reborn, "spawn and player positions delivered");
        network.receive(id, request("accept_teleportation").varint(*teleport).take());
        tick();
        require(players.find(id) && !players.find(id)->awaiting_position && players.find(id)->position == body.position,
                "session confirms the same position");
        return body.position;
    }
};

void check_log(const app::Config& c, const server::ServerData& data, const WorldDump& expected,
               std::optional<Vec3> first, const std::vector<Vec3>& respawns) {
    storage::PosixFilesystem fs;
    const auto saved = storage::WorldDirectory(fs, c.world, c.version, std::string(player_rules), c.entity_namespace)
                           .recover().value().value();
    require(saved.notes.empty() && saved.checkpoint.state.time < expected.time, "uncheckpointed play reached the journal");
    std::vector<Vec3> recorded;
    for (const auto& tick : saved.inputs) {
        for (const auto& command : tick.commands) {
            if (const auto* p = contracts::get_if<PlayerPresence>(&command.body); first && p && p->present && p->player == alice) {
                require(p->position == *first, "the initial placement is logged");
                first.reset();
            }
            if (const auto* p = contracts::get_if<PlayerRespawn>(&command.body); p && p->player == alice)
                recorded.push_back(p->position);
        }
    }
    require(!first && recorded == respawns, "every resolved respawn is logged in order");
    World replay(c, data, World::Open::existing);
    require(replay.engine().dump() == expected, "replay uses the logged coordinates without drawing again");
}

CIRCUIT_TEST("signed seed input rejects overflow and nonnumeric suffixes") {
    for (const std::string value : {"9223372036854775808", "-9223372036854775809", "18446744073709551615",
                                    "10.5", "--1", "x1", "12x", "", "- 42"}) {
        bool refused = false;
        try {
            (void)app::parse_config("seed=" + value + "\n").bundle();
        } catch (const std::invalid_argument&) {
            refused = true;
        }
        require(refused, "reject invalid seed");
    }
    require(app::parse_config("seed=-1\n").seed == UINT64_MAX, "preserve signed seed bits");
}

CIRCUIT_TEST("shared spawn angle on join and respawn follows the imported world") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto c = app::parse_config("online-mode=false\nallow-local-commands=true\nplayer-rules=true\n"
                                   "entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\n"
                                   "game-mode=survival\nview-distance=2\nsimulation-distance=1\ngame-rule.spawnRadius=0\n");
        c.version = version;
        const auto& bundle = c.bundle();
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Directory directory;
        c.world = directory.path / "world";
        const auto source = directory.path / "source";
        server::anvil::export_world({}, bundle, source, {.spawn_angle = -112.5f}).value();
        app::import_from(c, *data, source, false);
        Session host(c, data);
        require(host.world.spawn_angle() == -112.5f, "imported nonzero heading");
        host.join();
        host.respawn();
    }
}

CIRCUIT_TEST("the seed hash on login and respawn follows the checkpoint through a restart") {
    struct Example {
        std::string_view text;
        std::int64_t hashed;
    };
    // Observed login fields on the two releases, with asymmetric bytes and both signed endpoints.
    constexpr Example cases[] = {
        {"0", 8794265229978523055LL},
        {"81985529216486895", -2535419513661138008LL},
        {"-81985529216486895", -7057503027422853611LL},
        {"9223372036854775807", 7179146226492139882LL},
        {"-9223372036854775808", 6374347445474471398LL}
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        auto c = app::parse_config("online-mode=false\nallow-local-commands=true\nplayer-rules=true\n"
                                   "entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\n"
                                   "game-mode=survival\nview-distance=2\nsimulation-distance=1\ngame-rule.spawnRadius=0\n");
        c.version = version;
        const auto& bundle = c.bundle();
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        for (auto example : cases) {
            Directory directory;
            c.world = directory.path;
            c.set("seed", std::string(example.text));
            const auto seed = static_cast<std::int64_t>(c.seed);
            {
                Session host(c, data);
                require(host.world.seed() == seed && host.world.hashed_seed() == example.hashed, "initial world seed");
                host.join();
                host.respawn();
                host.world.save(host.players.next_ticket(), World::SavePoint::shutdown);
            }
            c.set("seed", "41");
            Session reopened(c, data);
            require(reopened.world.seed() == seed && reopened.world.hashed_seed() == example.hashed, "saved seed takes precedence");
            reopened.join();
            reopened.respawn();
        }
    }
}

CIRCUIT_TEST("overworld sessions preserve the spawn radius through death, journal replay and restart") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Directory directory;
        auto c = app::parse_config("online-mode=false\nallow-local-commands=true\nplayer-rules=true\n"
                                   "entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\nseed=41\n"
                                   "game-mode=survival\nview-distance=2\nsimulation-distance=1\nlog-sync-ticks=1\n");
        c.world = directory.path;
        c.version = version;
        const auto& bundle = c.bundle();
        const auto jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        // client/player_data compares the range and whether any of four
        // respawns moved. Its recordings do not specify the random offsets.
        const auto within = [](Vec3 p) {
            return p.y == center.y && std::abs(p.x - center.x) <= 10 && std::abs(p.z - center.z) <= 10;
        };
        Vec3 first;
        std::vector<Vec3> respawns;
        WorldDump expected;
        {
            Session host(c, data);
            first = host.join();
            require(within(first) && first != center, "measured first join away from the center within the default radius");
            for (int i = 0; i < 4; ++i) respawns.push_back(host.respawn());
            require(std::ranges::all_of(respawns, within) &&
                    std::ranges::any_of(respawns, [](Vec3 p) { return p != center; }), "respawns spread over the surface");
            expected = host.world.engine().dump();
        }
        check_log(c, *data, expected, first, respawns);
        {
            Session resumed(c, data);
            require(resumed.join() == respawns.back(), "reconnecting preserves the previous body");
            resumed.world.save(resumed.players.next_ticket());
            resumed.command("gamerule spawnRadius 0");
            require(resumed.respawn() == center, "zero radius uses the exact center");
            expected = resumed.world.engine().dump();
        }
        check_log(c, *data, expected, {}, {center});
        {
            Session restarted(c, data);
            require(game_rule_value(bundle, restarted.world.engine().dump().game_rules, "spawnRadius") == 0,
                    "the journaled radius survives startup");
            require(restarted.join() == center && restarted.respawn() == center, "zero radius on the next session");
        }
    }
}
} // namespace
