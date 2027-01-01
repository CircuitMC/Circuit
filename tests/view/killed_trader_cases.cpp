// SPDX-License-Identifier: AGPL-3.0-only
#include "command_exchange.hpp"
#include <format>

// The servers of villages/offers summon a trader, read it and kill it in one
// tick. Every state between must be one that a world can be saved with.
namespace circuit::test {
namespace {
using exchange::Server;

CIRCUIT_TEST("a trader killed in the tick of its summon leaves a state that a world can keep") {
    for (const bool modern : {false, true}) {
        const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const char* version = modern ? "java-1.21.8" : "java-1.21.4";
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        const auto data = std::make_shared<const server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        for (const std::string what : {"villager ~ ~ ~ {NoAI:1b,Silent:1b,Tags:[\"s\"],Xp:300,VillagerData:{profession:\"minecraft:armorer\",level:3,type:\"minecraft:plains\"}}",
                                       "villager ~ ~ ~ {NoAI:1b,Tags:[\"s\"]}", "villager ~ ~ ~ {Tags:[\"s\"]}", "wandering_trader ~ ~ ~ {NoAI:1b,Silent:1b,Tags:[\"s\"]}",
                                       "zombie_villager ~ ~ ~ {NoAI:1b,Tags:[\"s\"]}", "pig ~ ~ ~ {NoAI:1b,Tags:[\"s\"]}", "zombie ~ ~ ~ {Tags:[\"s\"]}"}) {
            Server host(version, data);
            const auto keep = [&](std::string_view when) {
                const auto state = host.engine->dump();
                try {
                    (void)runtime::server_engine_factory()(bundle, 0, host.options, &state);
                } catch (const std::exception& error) {
                    throw std::runtime_error(std::format("{} {} {}: {}", version, what, when, error.what()));
                }
            };
            (void)host.command("summon " + what);
            keep("summoned");
            (void)host.command("data get entity @e[tag=s,limit=1]");
            (void)host.command("kill @e[tag=s]");
            keep("killed later");
            for (int i = 0; i < 25; ++i) host.tick(1), keep(std::format("dead for {} ticks", i));
            for (const auto& line : {"summon " + what, std::string("kill @e[tag=s]")})
                host.network.receive(host.id, host.play("chat_command").string(line).take());
            for (int i = 0; i < 25; ++i) host.tick(1), keep(std::format("killed at once, {} ticks", i));
        }
    }
}

} // namespace
} // namespace circuit::test
