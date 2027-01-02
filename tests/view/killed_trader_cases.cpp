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
            for (int batch = 0; batch < 3; ++batch) {
                for (int i = 0; i < 10; ++i)
                    for (const auto& line : {"summon " + what, std::string("data get entity @e[tag=s,limit=1]"), std::string("kill @e[tag=s]")})
                        host.network.receive(host.id, host.play("chat_command").string(line).take());
                for (int i = 0; i < 2; ++i) host.tick(1), keep(std::format("ten at once, batch {}, {} ticks", batch, i));
            }
        }
    }
}

CIRCUIT_TEST("villagers and zombie villagers arrive with the offers of the careers scene") {
    for (const bool modern : {false, true}) {
        const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const char* version = modern ? "java-1.21.8" : "java-1.21.4";
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        const auto data = std::make_shared<const server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        Server host(version, data);
        for (const std::string job : {"armorer", "none"})
            for (const std::string kind : {"villager", "zombie_villager"}) {
                std::string line = "summon " + kind + " .5 -60 1.5 {UUID:[I;7,0,0,1],VillagerData:{type:\"minecraft:plains\",profession:\"minecraft:" +
                    job + "\",level:1},Xp:9,Offers:{Recipes:[{buy:{id:\"minecraft:emerald\",count:8},buyB:{id:\"minecraft:book\",count:1},"
                    "sell:{id:\"minecraft:clock\",count:1},uses:0,maxUses:4,xp:1,priceMultiplier:0.1f,rewardExp:1b},"
                    "{buy:{id:\"minecraft:paper\",count:12},sell:{id:\"minecraft:emerald\",count:1},uses:0,maxUses:8,xp:1,"
                    "priceMultiplier:0.05f,rewardExp:1b}]},Silent:1b";
                if (kind == "zombie_villager") line += ",active_effects:[{id:\"minecraft:weakness\",duration:900}]";
                std::string heard;
                for (const auto& text : host.command(line + "}")) heard += text + "\n";
                int found{};
                for (const auto& e : host.engine->dump().overworld().entities)
                    if (e.village_family()) ++found, require(e.resident().profile.offers.size() == 2, "both offers");
                require(found == 1, std::string(version) + " " + job + " " + kind + ": " + heard);
                (void)host.command("kill @e[type=" + kind + "]");
                host.tick(25);
            }
    }
}

} // namespace
} // namespace circuit::test
