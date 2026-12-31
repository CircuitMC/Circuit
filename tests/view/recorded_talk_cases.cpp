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
            Server server(("java-" + version).c_str(), data);
            prepare(server, *data, modern);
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

CIRCUIT_TEST("place answers for features, structures, templates and jigsaws like the official servers") {
    talk("talk_place", "talk_place/lab", [](Server& server, const server::ServerData& data, bool modern) {
        server.options.generator = server::world_generator(server.bundle, *data.packs, {}, 1);
        const auto state = server.engine->dump();
        server.engine = runtime::server_engine_factory()(server.bundle, 1, server.options, &state);
        // Where the recorded player stood, for the commands that name no place.
        (void)server.command(modern ? "tp @s -2.5 -60 -5.5" : "tp @s -6.5 -60 3.5");
    });
}

} // namespace
} // namespace circuit::test::exchange
