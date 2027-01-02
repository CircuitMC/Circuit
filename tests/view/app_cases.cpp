// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/fixtures.hpp"
#include "../../app/world.hpp"
#include "../../src/view/sessions.hpp"
#include "../support/check.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <cstdlib>
#include <fstream>

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;
constexpr auto ns = "63f9ab5a-38ea-4024-b27d-e4754881f540";
constexpr auto level = DimensionId::overworld;

struct Temp {
    std::filesystem::path path;
    Temp() {
        auto name = (std::filesystem::temp_directory_path() / "circuit-app-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create test directory");
        path = name;
    }
    ~Temp() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

template<class F> bool fails(F f) {
    try { f(); } catch (const std::exception&) { return true; }
    return false;
}

CIRCUIT_TEST("allow-flight is an explicit server setting independent of game mode and local commands") {
    require(!app::parse_config("").allow_flight, "check floating by default");
    require(!app::parse_config("allow-flight=false").allow_flight, "retain the check");
    const auto allowed = app::parse_config("allow-flight=true");
    require(allowed.allow_flight && !allowed.allow_local_commands && !allowed.offline && allowed.game_mode == 0,
            "flight exemption changes no other permission or mode");
    for (auto bad : {"", "1", "yes", "TRUE", "false "})
        require(fails([&] { (void)app::parse_config(std::string("allow-flight=") + bad); }),
                "reject non-boolean allow-flight");
}

CIRCUIT_TEST("server listing visibility defaults to open and requires an explicit boolean") {
    require(!app::parse_config("").hide_online_players, "the sample is enabled by default");
    require(app::parse_config("hide-online-players=true").hide_online_players, "suppress the status sample");
    require(!app::parse_config("hide-online-players=false").hide_online_players, "enable the status sample");
    for (auto bad : {"", "1", "yes", "False", "true "})
        require(fails([&] { (void)app::parse_config(std::string("hide-online-players=") + bad); }),
                "only lowercase true or false is accepted");
}

CIRCUIT_TEST("server config uses explicit offline mode, versioned rules and bounded values") {
    const auto defaults = app::parse_config("");
    require(!defaults.offline && defaults.address == "127.0.0.1" && !defaults.entity_namespace && !defaults.allow_local_commands, "safe defaults");
    const auto local = app::parse_config("online-mode=false\nallow-local-commands=true\n");
    require(local.allow_local_commands && local.bundle().protocol == 772, "explicit loopback commands");
    for (auto bad : {"allow-local-commands=yes", "allow-local-commands=true",
                     "online-mode=false\nallow-local-commands=true\nbind-address=0.0.0.0",
                     "online-mode=false\nallow-local-commands=true\nbind-address=::"})
        require(fails([&] { (void)app::parse_config(bad).bundle(); }), "do not expose local commands");
    const auto c = app::parse_config("# settings\r\n\n  online-mode=false\r\nport=0\ngame-version=java-1.21.4\n"
        "game-mode=creative\nmotd=one=two\nview-distance=2\nsimulation-distance=1\ncompression-threshold=-1\n"
        "data-pack=first\ndata-pack=second\nseed=9\ngame-rule.doDaylightCycle=false\n");
    require(c.offline && c.port == 0 && c.game_mode == 1 && c.motd == "one=two" && c.view == 2 &&
            c.simulation == 1 && c.compression == -1 && c.seed == 9 && c.packs.packs.size() == 2 &&
            c.packs.packs[1] == "second" && c.bundle().protocol == 769 && c.rules.at("doDaylightCycle") == 0,
            "preserve order and the first equals sign");
    const auto world = app::parse_config("world-directory=world\nautosave-ticks=1200\nlog-sync-ticks=1\n"
                                          "game-rule.spawnRadius=3\ngame-rule.keepInventory=true\n");
    require(world.world == "world" && world.autosave == 1200 && world.sync == 1 &&
            world.rules.at("keepInventory") == 1 && world.rules.at("spawnRadius") == 3, "new world settings");
    for (auto bad : {"port", "port=-1", "port=65536", "game-mode=other", "seed=1x", "view-distance=1",
                     "simulation-distance=9", "log-sync-ticks=0", "autosave-ticks=1", "game-version=unknown",
                     "unknown=1", "online-mode=0", "floor-y=319", "game-rule.invalid=0", "game-rule.keepInventory=maybe",
                     "entity-namespace=1234", "entity-namespace=00000000-0000-0000-0000-000000000000"})
        require(fails([&] { (void)app::parse_config(bad).bundle(); }), bad);
}

CIRCUIT_TEST("server world replays inputs before cleaning stale player tickets and presences") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool persistent : {false, true}) {
            Temp directory;
            auto c = app::parse_config("floor-y=0\nseed=41\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
            c.version = version;
            c.world = directory.path;
            if (persistent) c.set("entity-namespace", ns);
            const auto data = server::load_server_data(c.bundle(), {}).value();
            WorldDump logged;
            std::uint64_t next{};
            {
                World w(c, data, World::Open::play);
                require(w.spawn() == Vec3{0.5, 1, 0.5}, "new spawn");
                require(fails([&] { World busy(c, data, World::Open::existing); }), "exclusive owner");
                w.commands().admit(ticket(1030, {}, 0)).value();
                w.commands().admit(AddTicket{1031, {}, 1, TicketType::player_loading}).value();
                w.commands().admit(PlayerPresence{{11, 12}, {1.5, 1., 1.5}}).value();
                w.advance();
                require(w.engine().block(level, {3, 0, 3}) == blocks::stone(), "generated floor");
                w.commands().admit(place({3, 0, 3}, blocks::air())).value();
                w.advance();
                logged = w.engine().dump();
                next = w.commands().next_admission();
                require(logged.overworld().presences.size() == 1 && logged.tickets.size() == 2 &&
                        w.engine().trace().empty() && logged.entity_namespace == c.entity_namespace, "strict input log state");
                // Deliberately leave the latest two ticks in the log.
            }
            c.floor_y = 25;
            c.seed = 77;
            auto wrong = c;
            wrong.set("entity-namespace", "94c129f5-5ae6-47cb-ae6f-9d8a12db3417");
            require(fails([&] { World invalid(wrong, data, World::Open::play); }), "wrong namespace");
            if (persistent) {
                wrong.entity_namespace.reset();
                require(fails([&] { World invalid(wrong, data, World::Open::play); }), "no implicit downgrade");
            }
            {
                World replay(c, data, World::Open::existing);
                require(replay.engine().dump() == logged && replay.commands().next_admission() == next, "exact replay");
            }
            {
                World resumed(c, data, World::Open::play);
                require(resumed.spawn() == Vec3{0.5, 1, 0.5} && resumed.next_ticket() == 1031, "keep spawn and forced ticket");
                resumed.advance();
                const auto cleaned = resumed.engine().dump();
                require(cleaned.overworld().presences.empty() && cleaned.tickets.size() == 1 &&
                        cleaned.tickets.front().id == 1030 && resumed.engine().block(level, {3, 0, 3}) == blocks::air(),
                        "remove only disconnected tickets and preserve the hole");
                resumed.save(1100);
            }
            World reopened(c, data, World::Open::play);
            require(reopened.next_ticket() == 1100 && reopened.engine().time() == 3, "checkpoint counters");
        }
    }
}

CIRCUIT_TEST("server world rejects player UUID conflicts before joining and releases presence on leave") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        app::Config c;
        c.version = version;
        c.set("entity-namespace", ns);
        c.rules["spawnChunkRadius"] = 0;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(c.bundle(), {}).value());
        World world(c, *data, World::Open::play);
        world.commands().admit(ticket(3, {}, 0)).value();
        world.advance();
        world.commands().admit(SpawnItem{{4.5, 5., 4.5}, {}, {items::stone, 1}}).value();
        world.advance();
        const auto uuid = world.engine().entity(level, {1})->uuid;
        world.commands().admit(RemoveTicket{3}).value();
        world.advance();
        view::Sessions::Config settings{2, 2, 1, 64, 1000, [&](const auto&) { return world.spawn(); }};
        settings.data = data;
        settings.entity_occupied = [&](protocol::Uuid id) { return world.entity_occupied(id); };
        view::Sessions sessions(c.bundle(), settings, world.commands());
        MemoryNetwork clients;
        MemoryOutbox out{clients};
        const auto admit = [&](protocol::Uuid id, const char* name) {
            auto peer = clients.connect(c.bundle().protocol);
            clients.admit({peer, {id.text(), name, false, {}}, "en_us", 2, 127, 1});
            return peer->id();
        };
        const auto conflict = admit({uuid.high, uuid.low}, "conflict");
        const auto accepted = admit({123, 9}, "accepted");
        sessions.process(clients, out, world.engine());
        require(!sessions.find(conflict) && sessions.find(accepted) && sessions.next_ticket() == 1002 &&
                world.commands().size() == 2, "no ticket for a conflicting UUID");
        sessions.prepare_tick(world.engine());
        world.advance();
        require(world.engine().dump().overworld().presences.size() == 1, "presence even with no inventory");
        clients.leave(accepted);
        sessions.process(clients, out, world.engine());
        world.advance();
        require(world.engine().dump().overworld().presences.empty() && world.engine().dump().tickets.empty(),
                "leave releases presence and tickets");
    }
}

CIRCUIT_TEST("server upgrades a full checkpoint and its log on play while export leaves the old manifest untouched") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Temp temp;
        app::Config c;
        c.world = temp.path;
        c.version = version;
        const auto& b = c.bundle();
        const auto data = server::load_server_data(b, {}).value();
        storage::PosixFilesystem fs;
        const auto manifest = [&] { return fs.read_file(c.world / "manifest").value(); };
        {
            storage::WorldDirectory old(fs, c.world, c.version, std::string(b.rules->id));
            WorldDump empty;
            empty.next_entity_id = 1;
            old.checkpoint({c.version, std::string(b.rules->id), c.seed, empty, {}}).value();
            Admissions input;
            old.append({1, input({ticket(1004, {}, 0)})}, true).value();
            old.append({2, input({place({1, 5, 1}, blocks::lamp())})}, true).value();
        }
        const auto before = manifest();
        const auto verify = [&](World::Open mode) {
            World w(c, data, mode);
            require(w.engine().time() == 2 && w.engine().block(level, {1, 5, 1}) == blocks::lamp() &&
                    w.commands().next_admission() >= 3, "replayed state and next admission");
        };
        verify(World::Open::existing);
        require(manifest() == before, "inspection preserves legacy manifest");
        verify(World::Open::play);
        std::string header;
        std::getline(std::ifstream(c.world / "manifest"), header);
        require(header == "circuit-world 2", "switched in place");
        verify(World::Open::existing);
    }
}

CIRCUIT_TEST("server world keeps opaque extras and rejects malformed metadata before rewriting a checkpoint") {
    Temp directory;
    app::Config c;
    c.world = directory.path;
    c.rules["spawnChunkRadius"] = 0;
    const auto& b = c.bundle();
    const auto data = server::load_server_data(b, {}).value();
    {
        World initial(c, data, World::Open::play);
        initial.advance();
        initial.save(1002);
    }
    storage::PosixFilesystem fs;
    const std::vector<std::byte> saved{std::byte{8}, std::byte{5}};
    auto directory_owner = [&] {
        return storage::WorldDirectory(fs, c.world, c.version, std::string(b.rules->id));
    };
    {
        auto lock = directory_owner();
        auto checkpoint = lock.recover().value().value().checkpoint;
        checkpoint.extras["circuit:players"] = saved;
        lock.checkpoint_columns(checkpoint).value();
    }
    {
        World resized(c, data, World::Open::play);
        resized.advance();
        resized.save(1004);
    }
    {
        auto lock = directory_owner();
        auto checkpoint = lock.recover().value().value().checkpoint;
        require(checkpoint.extras.at("circuit:players") == saved, "do not lose other systems' data");
        checkpoint.extras.at("circuit:server").push_back(std::byte{0});
        lock.checkpoint_columns(checkpoint).value();
    }
    require(fails([&] { World invalid(c, data, World::Open::play); }), "reject trailing metadata");
    require(fails([&] { World invalid(c, data, World::Open::existing); }), "still rejected on export");
}

CIRCUIT_TEST("server world rejects unrelated directories and overlapping Anvil paths before locking") {
    namespace fs = std::filesystem;
    Temp temp;
    app::Config c;
    c.world = temp.path / "world";
    const auto data = server::load_server_data(c.bundle(), {}).value();
    fs::create_directory(c.world);
    const auto lock = c.world / "session.lock";
    const auto marker = c.world / "notes.tmp";
    std::ofstream(marker) << "keep";
    const auto reject = [&] {
        require(fails([&] { World w(c, data, World::Open::play); }), "reject an unrelated destination");
        require(fails([&] { app::import_from(c, data, temp.path / "missing", false); }), "do not adopt destination");
        require(fs::file_size(marker) == 4, "unrelated files survive");
    };
    reject();
    require(!fs::exists(lock), "do not acquire a lock");
    std::ofstream(lock) << "other-owner";
    std::ofstream(c.world / "level.dat") << "anvil";
    reject();
    std::ofstream(c.world / "manifest") << "circuit-world 1\n";
    reject();
    require(fails([&] { app::import_from(c, data, c.world, false); }), "no in-place import");
    require(fs::file_size(lock) == 11, "Anvil lock unchanged");
    fs::create_directory_symlink(c.world, temp.path / "alias");
    const auto source = c.world;
    c.world = temp.path / "alias" / "child";
    require(fails([&] { app::import_from(c, data, source, false); }) && !fs::exists(c.world), "no nested import");
    for (const auto& target : {source, c.world, temp.path})
        require(fails([&] { app::check_export_paths(source, target); }), "no nested export");
    c.world = temp.path / "empty";
    require(fails([&] { app::import_from(c, data, source, false); }) && !fs::exists(c.world), "no invalid import debris");
    fs::create_directory(c.world);
    fs::create_symlink(lock, c.world / "session.lock");
    std::ofstream(c.world / "manifest") << "circuit-world 1\n";
    require(fails([&] { World w(c, data, World::Open::play); }) && fs::file_size(lock) == 11, "no linked lock");
}

CIRCUIT_TEST("a hardcore world stays hardcore through saves, exports and imports") {
    Temp temp;
    require(app::parse_config("player-rules=v15\nhardcore=true").host_rules.hardcore && !app::parse_config("").host_rules.hardcore, "a property for new worlds");
    require(fails([] { (void)app::parse_config("player-rules=true\nentity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\nhardcore=true").bundle(); }), "v15 only");
    app::Config c;
    c.player_rules = c.use_v15 = true;
    c.set("entity-namespace", "63f9ab5a-38ea-4024-b27d-e4754881f540");
    c.world = temp.path / "world";
    c.difficulty = 1;
    c.host_rules.hardcore = true;
    const auto data = server::load_server_data(c.bundle(), {}).value();
    {
        World w(c, data, World::Open::play);
        require(w.hardcore() && w.difficulty() == 3, "made so");
        w.advance();
        w.save(w.next_ticket(), World::SavePoint::shutdown);
    }
    c.host_rules.hardcore = false;
    {
        World w(c, data, World::Open::play);
        w.advance();
        require(w.hardcore() && w.difficulty() == 3 && w.engine().dump().difficulty == 3, "reopened without the property");
        w.export_to(temp.path / "copy");
        w.save(w.next_ticket(), World::SavePoint::shutdown);
    }
    c.world = temp.path / "again";
    (void)app::import_from(c, data, temp.path / "copy", false);
    require(World(c, data, World::Open::play).hardcore(), "taken from level.dat");
}

CIRCUIT_TEST("server world never removes a preexisting Anvil staging directory") {
    Temp temp;
    const auto target = temp.path / "export";
    const auto partial = temp.path / "export.partial";
    std::filesystem::create_directory(partial);
    std::ofstream(partial / "keep") << "mine";
    app::Config c;
    c.world = temp.path / "world";
    const auto data = server::load_server_data(c.bundle(), {}).value();
    World w(c, data, World::Open::play);
    require(fails([&] { w.export_to(target); }), "reject staging path");
    require(!server::anvil::export_world(w.engine().dump(), c.bundle(), target, {}), "library also protects staging");
    require(!std::filesystem::exists(target) && std::filesystem::file_size(partial / "keep") == 4, "staging untouched");
}

CIRCUIT_TEST("server fixture commands reject ambiguous actions and invalid tolerances") {
    const auto run = [](std::vector<std::string> options) {
        std::vector<char*> args;
        for (auto& option : options) args.push_back(option.data());
        return app::fixtures(static_cast<int>(args.size()), args.data(), runtime::strict_engine_factory());
    };
    const auto path = std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/reference/lever_attachment.ctrace";
    for (auto bad : {"nan", "inf", "1oops", "-1", "1.01", "1e309", "", "--output"})
        require(run({"fixture", "--diff-fixtures", path, path, "--tolerance", bad}) == 2, bad);
    for (auto ok : {"0", "1", "1e-4"})
        require(run({"fixture", "--diff-fixtures", path, path, "--tolerance", ok}) == 0, ok);
    require(run({"fixture", "--diff-fixtures", path, path, "--check-fixture", "missing"}) == 2, "mixed commands");
    require(run({"fixture", "--diff-fixtures", path, path, "--diff-fixtures", path, path}) == 2, "repeated command");
    // A diff parses the selection without opening the jar.
    require(run({"fixture", "--experiment", "minecart_improvements", "--vanilla-jar", "unused.jar",
                 "--diff-fixtures", path, path}) == 0, "one experiment before the command");
    require(run({"fixture", "--diff-fixtures", path, path, "--vanilla-jar", "unused.jar",
                 "--experiment", "minecart_improvements"}) == 0, "one experiment after the command");
    require(run({"fixture", "--experiment", "minecart_improvements", "--vanilla-jar", "unused.jar",
                 "--diff-fixtures", path, path, "--experiment", "redstone_experiments"}) == 0, "two experiments");
    require(run({"fixture", "--experiment", "minecart_improvements", "--vanilla-jar", "unused.jar",
                 "--diff-fixtures", path, path, "--experiment", "minecart_improvements"}) == 2, "one experiment twice");
    require(run({"fixture", "--check-fixture", path, "--tolerance", "1"}) == 2, "unused tolerance");
    require(run({"fixture", "--check-fixture", path, "--output", path}) == 2, "unused output");
    require(run({"fixture", "--check-fixture", path, "--check-fixture", path}) == 0, "repeatable check");
}

CIRCUIT_TEST("difficulty uses the configured value on restart before the first tick") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Temp directory;
        auto c = app::parse_config("difficulty=easy\nlog-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        c.world = directory.path;
        c.version = version;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(c.bundle(), {}).value());
        {
            World world(c, *data, World::Open::play);
            world.commands().admit(SetDifficulty{2}).value();
            world.advance();
            require(world.engine().dump().difficulty == 2, "save the changed difficulty");
        }
        World world(c, *data, World::Open::play);
        auto state = world.session_state();
        require(state.difficulty == 2 && c.difficulty == 1, "replay retained the last setting before startup");
        view::Sessions::Config settings{2, 2, 1, 64, world.next_ticket(), [&](const auto&) { return world.spawn(); }};
        settings.data = data;
        settings.allow_local_commands = true;
        settings.difficulty = c.difficulty;
        view::Sessions sessions(c.bundle(), std::move(settings), world.commands());
        sessions.restore(state);
        MemoryNetwork network;
        MemoryOutbox out(network);
        auto peer = network.connect(c.bundle().protocol);
        network.admit({peer, {protocol::Uuid{1, 5}.text(), "Alice", false, {}}, "en_us", 2, 127, 1});
        const server::Wire wire(c.bundle().protocol);
        const auto command = wire.serverbound(protocol::State::play, "chat_command");
        sessions.process(network, out, world.engine());
        const auto next = world.commands().next_admission();
        network.receive(peer->id(), protocol::Writer().varint(command).string("difficulty easy").take());
        sessions.process(network, out, world.engine());
        require(world.commands().next_admission() == next, "the configured value is already visible before the first tick");
        sessions.prepare_tick(world.engine());
        world.advance();
        require(world.engine().dump().difficulty == 1, "startup replaced the saved difficulty");
    }
}
} // namespace
