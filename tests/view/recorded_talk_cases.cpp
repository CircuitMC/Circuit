// SPDX-License-Identifier: AGPL-3.0-only
// Conversations of tools/probe (commands/talk_*) against the same commands here.
#include "command_exchange.hpp"
#include "../../src/server/world_generator.hpp"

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

CIRCUIT_TEST("item modify answers for players, creatures and chests like the official servers") {
    talk("talk_modify", "talk_modify/modify", [](Server&, const server::ServerData&, bool) {});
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

CIRCUIT_TEST("place answers for features, structures, templates and jigsaws like the official servers") {
    talk("talk_place", "talk_place/lab", [](Server& server, const server::ServerData& data, bool modern) {
        server.options.generator = server::world_generator(server.bundle, *data.packs, {}, 0);
        // Where the recorded player stood, for the commands that name no place.
        (void)server.command(modern ? "tp @s -2.5 -60 -5.5" : "tp @s -6.5 -60 3.5");
    });
}

} // namespace
} // namespace circuit::test::exchange
