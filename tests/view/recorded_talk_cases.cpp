// SPDX-License-Identifier: AGPL-3.0-only
// Conversations of tools/probe (commands/talk_*) against the same commands here.
#include "pack_exchange.hpp"

namespace circuit::test::exchange {
namespace {

// Both releases run even when the first one differs.
template <class Prepare>
void talk(const std::string& name, const std::string& pack, Prepare prepare) {
    std::string failures;
    for (const bool modern : {false, true}) {
        const auto data = content(modern, pack);
        if (!data) continue;
        const std::string version = modern ? "1.21.8" : "1.21.4";
        try {
            Server server(("java-" + version).c_str(), data, {}, false, [](view::Sessions::Config& config) {
                config.local_seed = 0;
            });
            prepare(server, *data, modern);
            const auto state = server.engine->dump();
            server.engine = runtime::server_engine_factory()(server.bundle, 0, server.options, &state);
            replay(server, name + "-" + version);
        } catch (const std::exception& error) {
            failures += std::string(failures.empty() ? "" : "\n") + error.what();
        }
    }
    require(failures.empty(), failures);
}

void pack_talk(const std::string& name, bool modern) {
    const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
    if (!jar) return;
    const char* version = modern ? "java-1.21.8" : "java-1.21.4";
    const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
    PackExchange files;
    files.options.vanilla_jar = jar;
    const bool placement = name.starts_with("talk_place-");
    const auto source = fs::path(CIRCUIT_SOURCE_DIR "/tests/fixtures/commands") / (placement ? "talk_place" : "talk_packs");
    const std::vector<std::string> packs = placement ? std::vector<std::string>{"lab"} : std::vector<std::string>{"one", "two"};
    for (const auto& pack : packs) {
        const auto dir = files.root / pack;
        fs::copy(source / pack, dir, fs::copy_options::recursive);
        files.options.packs.push_back(dir);
    }
    files.active = std::make_shared<server::ServerData>(server::load_server_data(bundle, files.options).value());
    Server server(version, files.active, {}, false, [&](view::Sessions::Config& config) {
        config.local_seed = 0;
        files.configure(config);
    });
    files.host = &server;
    server.edit_pack = [&](std::string_view line) { files.edit(line); };
    if (placement) {
        server.options.generator = server::world_generator(bundle, *files.active->packs, {}, 0);
        // Position of the recorded player for commands with no coordinates.
        (void)server.command(modern ? "tp @s -2.5 -60 -5.5" : "tp @s -6.5 -60 3.5");
    }
    auto state = server.engine->dump();
    require(server::rebind_packs(state, *files.active, *files.active).has_value(), "initial load");
    server.engine = runtime::server_engine_factory()(bundle, 0, server.options, &state);
    replay(server, name);
}

CIRCUIT_TEST("pack conversation with broken winning entries (1.21.4)") { pack_talk("talk_broken-1.21.4", false); }
CIRCUIT_TEST("pack conversation with reload and selection (1.21.4)") { pack_talk("talk_packs-1.21.4", false); }
CIRCUIT_TEST("pack conversation with reload and selection (1.21.8)") { pack_talk("talk_packs-1.21.8", true); }

CIRCUIT_TEST("item modify answers for players, creatures and chests like the official servers") {
    talk("talk_modify", "talk_modify/modify", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("attribute answers for players, creatures and things like the official servers") {
    talk("talk_attributes", "talk_quiet/quiet", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("debug answers for tracing functions like the official servers") {
    talk("talk_debug", "talk_debug/trace", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("quiet answers for commands with feedback off like the official servers") {
    talk("talk_quiet", "talk_quiet/quiet", [](Server& server, const server::ServerData&, bool modern) {
        // The day clock was already frozen when the probe queried it.
        (void)server.command(modern ? "time set 2" : "time set 1");
    });
}

CIRCUIT_TEST("worldborder answers and changes behind execute, in functions and in command blocks") {
    talk("talk_border", "talk_border/border", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("large fills, clones and biome fills end where the game rule ends them") {
    talk("talk_limits", "talk_limits/fills", [](Server& server, const server::ServerData&, bool) {
        (void)server.command("forceload add -16 -16 63 63"); // the probe keeps its area loaded
    });
}

CIRCUIT_TEST("names of teams, objectives and boss bars with parts, translations and events") {
    talk("talk_names", "syntax", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("every form of every command answers and stores like the official servers") {
    talk("talk_forms", "syntax", [](Server& server, const server::ServerData&, bool) {
        (void)server.command("forceload add -16 -16 47 47"); // the probe keeps its area loaded
    });
}

CIRCUIT_TEST("stored results of forced chunks, boss bars, attributes, sounds and particles") {
    talk("talk_results", "syntax", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("edits of entities answer and leave what the official servers leave") {
    talk("talk_edits", "syntax", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("flags of entities that are no monsters answer like the official servers") {
    talk("talk_flags", "syntax", [](Server&, const server::ServerData&, bool) {});
}

CIRCUIT_TEST("scoreboard players set assigns negative scores to the walkers of the ways probe") {
    for (const bool modern : {false, true}) {
        const auto data = content(modern);
        if (!data) continue;
        Server server(modern ? "java-1.21.8" : "java-1.21.4", data);
        server.command("scoreboard objectives add wfar dummy");
        for (int x : {2, 3, 4}) {
            server.command(std::format("summon pig {} -60 2 {{NoAI:1b,NoGravity:1b,PersistenceRequired:1b}}", x));
            if (x < 4) server.command(std::format("tag @e[type=pig,x={},y=-60,z=2,distance=..0.9] add walker", x));
        }
        server.command("scoreboard players set @e[tag=walker] wfar -100000000");
        const auto state = server.engine->dump();
        int pigs{};
        for (const auto& e : state.overworld().entities) {
            if (e.kind != EntityKind::pig) continue;
            ++pigs;
            const auto score = server.score(protocol::Uuid{e.uuid.high, e.uuid.low}.text(), "wfar");
            require(e.position.x < 4 ? score == -100000000 : !score, "only walkers receive the initial distance");
        }
        require(pigs == 3, "two walkers and a bystander");
    }
}

CIRCUIT_TEST("place answers for features, structures, templates and jigsaws (1.21.4)") { pack_talk("talk_place-1.21.4", false); }
CIRCUIT_TEST("place answers for features, structures, templates and jigsaws (1.21.8)") { pack_talk("talk_place-1.21.8", true); }

} // namespace
} // namespace circuit::test::exchange
