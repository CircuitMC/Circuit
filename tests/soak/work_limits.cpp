// SPDX-License-Identifier: AGPL-3.0-only
#include "rig.hpp"
#include "../../app/server_properties.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/runtime/strict.hpp>
#include <fstream>

namespace circuit::test::soak {
namespace {
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};
constexpr const char* limited[]{"randomTickSpeed", "maxCommandChainLength"};

CIRCUIT_TEST("work limits reject oversized rules before a tick starts") {
    for (auto game : versions) {
        const auto& bundle = **BundleRegistry::select_for_simulation(game);
        auto strict = runtime::strict_engine_factory()(bundle, 7, {}, nullptr);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, nullptr);
        // No ticking columns, even if a regression admits the largest input.
        std::uint64_t admission{};
        for (const auto* name : limited) {
            const auto limit = rule_work_limit(name);
            require(check_game_rule(bundle, {name, limit}).has_value() && !check_game_rule(bundle, {name, limit + 1}),
                    "the last accepted value and the first refusal");
            const std::vector<Command> commands{{++admission, SetGameRule{name, limit}}, {++admission, SetGameRule{name, INT32_MAX}}};
            strict->advance(commands);
            oracle->advance(commands);
            const auto state = strict->dump();
            require(state == oracle->dump() && strict->trace() == oracle->trace() && strict->changes() == oracle->changes(),
                    "the same admissions and random state");
            require(game_rule_value(bundle, state.game_rules, name) == limit &&
                    std::ranges::any_of(strict->trace(), [&](const auto& event) {
                        return event.kind == TraceKind::command_rejected && event.a == admission;
                    }), "the rejected command kept the previous value");
            auto config = app::parse_config(std::format("game-rule.{}=2147483647", name));
            config.version = game;
            try {
                (void)config.bundle();
                require(false, "an excessive initial setting");
            } catch (const std::invalid_argument& e) {
                const std::string_view reason = e.what();
                require(reason.contains(name) && reason.contains(std::to_string(limit)), "name the rule and its limit");
            }
        }
    }
}

CIRCUIT_TEST("work limits leave random ticks active at the maximum accepted speed") {
    for (auto game : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        WorldDump state;
        state.entity_namespace = entity::Uuid{7, 29};
        state.next_entity_id = 1;
        runtime::EngineOptions options;
        options.chunk_lifecycle = runtime::ChunkLifecycle::live;
        options.flat_layers = {{"minecraft:bedrock", 1}, {"minecraft:dirt", 2}, {"minecraft:grass_block", 1}};
        auto strict = runtime::strict_engine_factory()(bundle, 7, options, &state);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, &state);
        const std::vector<Command> setup{
            {1, SetGameRule{"randomTickSpeed", 0}},
            {2, AddTicket{1, {}, 0, TicketType::player_loading, 31}},
            {3, AddTicket{2, {}, 0, TicketType::player_simulation, 31}},
            {4, PlayerPresence{{1, 1}, {8.5, -60, 8.5}}}};
        strict->advance(setup);
        oracle->advance(setup);
        const auto before = strict->dump().overworld().random_tick;
        const std::vector<Command> commands{{5, SetGameRule{"randomTickSpeed", 1'000'000}}};
        strict->advance(commands);
        oracle->advance(commands);
        const auto after = strict->dump();
        require(after.game_rules.at("randomTickSpeed") == 1'000'000 && before != after.overworld().random_tick,
                "the accepted tick consumed random positions");
        require(after == oracle->dump() && strict->trace() == oracle->trace() && strict->changes() == oracle->changes(),
                "both engines made the same picks");
    }
}

CIRCUIT_TEST("work limits apply to pack functions, execute and player commands") {
    Rig::Directory pack;
    std::ofstream(pack.path / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})";
    const auto folder = pack.path / "data/probe/function";
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "speed.mcfunction") << "execute as @s run gamerule randomTickSpeed 2147483647\n";
    std::ofstream(folder / "chain.mcfunction") << "gamerule maxCommandChainLength 2147483647\n";
    for (auto game : versions) {
        const auto& b = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto data = server::load_server_data(b, {{}, {pack.path}}).value();
        for (const auto* name : limited) {
            const auto why = std::format("Circuit limits {} to {}", name, rule_work_limit(name));
            require(std::ranges::any_of(data.functions.notes(), [&](const auto& note) { return note.contains(why); }),
                    "the pack reports the rejected line and its limit");
        }
        Script script;
        script.version = game;
        if (!official_jar(b.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8")) continue;
        Tally tally;
        Rig rig(script, tally);
        rig.run("Alice join");
        rig.run("wait 2");
        for (const auto* name : limited) {
            tally.replies.clear();
            rig.run(std::format("Alice op gamerule {} {}", name, rule_work_limit(name) + 1));
            rig.run("wait 1");
            require(!rig.engine().dump().game_rules.contains(name), "the player cannot set an oversized rule");
            require(std::ranges::any_of(tally.replies, [](const auto& reply) { return reply.first.contains("argument.integer.big"); }),
                    "the client reads the supported maximum");
        }
        rig.finish();
    }
}

CIRCUIT_TEST("work limits on neighbor updates apply to explicit and unlimited settings") {
    Rig::Directory dir;
    const auto file = dir.path / "server.properties";
    for (const auto requested : {-1, INT32_MAX, 0, 17}) {
        std::ofstream(file) << "max-chained-neighbor-updates=" << requested << '\n';
        app::PropertiesFile properties(file);
        const auto used = properties.config().host_rules.chain;
        const bool excessive = requested < 0 || requested > HostRules::default_chain;
        require(used == (excessive ? HostRules::default_chain : requested), "retain finite limits up to the default");
        require(excessive == std::ranges::any_of(properties.notes(), [](const auto& note) {
            return note.contains("max-chained-neighbor-updates");
        }), "report a changed setting");
    }
}

CIRCUIT_TEST("work limits recover old checkpoints and unapplied journals on both releases") {
    for (auto game : versions) for (bool logged : {false, true}) {
        Rig::Directory dir;
        auto config = app::parse_config("player-rules=v15\nentity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n"
                                        "game-rule.spawnChunkRadius=0\nlog-sync-ticks=1\n");
        config.version = game;
        config.world = dir.path;
        const auto& b = config.bundle();
        const auto data = server::load_server_data(b, {}).value();
        std::uint64_t next{};
        {
            app::World world(config, data, app::World::Open::play);
            world.advance();
            next = world.commands().next_admission();
            world.save(1000);
        }
        {
            storage::PosixFilesystem fs;
            storage::WorldDirectory old(fs, config.world, game, std::string(b.rules->id), config.entity_namespace, storage::WalMode::prefixes);
            auto checkpoint = old.recover().value().value().checkpoint;
            require(checkpoint.state.tickets.empty(), "no ticking columns even if a regression admits the old value");
            if (logged) {
                old.checkpoint_columns(checkpoint).value();
                old.append({checkpoint.state.time + 1, {{next, SetGameRule{"randomTickSpeed", INT32_MAX}},
                            {next + 1, SetGameRule{"maxCommandChainLength", INT32_MAX}}, {next + 2, SetHostRules{{.chain = -1}}},
                            {next + 3, SetGameRule{"keepInventory", 1}}}}, true).value();
            } else {
                for (const auto* name : limited) checkpoint.state.game_rules[name] = INT32_MAX;
                checkpoint.state.host_rules.chain = INT32_MAX;
                old.checkpoint_columns(std::move(checkpoint)).value();
            }
        }
        WorldDump recovered;
        {
            app::World world(config, data, app::World::Open::play);
            const auto state = world.engine().dump();
            require(state.host_rules.chain == HostRules::default_chain &&
                    game_rule_value(b, state.game_rules, "maxCommandChainLength") == 65536 &&
                    game_rule_value(b, state.game_rules, "randomTickSpeed") == (logged ? 3 : 1'000'000),
                    "cap the saved values and ignore refused writes");
            require(state.time == (logged ? 2u : 1u) && state.game_rules.contains("keepInventory") == logged,
                    "replay the rest of the same tick exactly once");
            world.advance();
            recovered = world.engine().dump();
            world.save(1000);
        }
        app::World reader(config, data, app::World::Open::existing);
        require(reader.engine().dump() == recovered, "the recovered world advances and reopens");
    }
}

CIRCUIT_TEST("work limits refuse a biome box before visiting intermediate columns") {
    for (auto game : versions) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        WorldDump state;
        state.entity_namespace = entity::Uuid{93, 221};
        state.next_entity_id = 1;
        auto strict = runtime::strict_engine_factory()(bundle, 93, {}, &state);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 93, {}, &state);
        const std::vector<Command> setup{
            {1, AddTicket{1, {}, 0, TicketType::forced, 33}},
            {2, AddTicket{2, {8, 0}, 0, TicketType::forced, 33}},
            {3, SetGameRule{"commandModificationBlockLimit", INT32_MAX}}};
        strict->advance(setup);
        oracle->advance(setup);
        // The corners are loaded, the middle is not. A late capacity check
        // would first try to copy the columns and fail on the gap.
        StoredPlacement place{};
        place.return_only = true;
        place.operation = FillBiome{{0, -60, 0}, {128, 200, 0}, "minecraft:desert"};
        const std::vector<Command> commands{{4, place}};
        strict->advance(commands);
        oracle->advance(commands);
        const auto records = strict->placement_updates();
        require(strict->dump() == oracle->dump() && strict->trace() == oracle->trace() &&
                std::ranges::equal(records, oracle->placement_updates()), "same refusal and unchanged columns");
        require(records.size() == 1 && records.front().result.status == PlacementStatus::capacity,
                "work limit before column traversal");
    }
}
} // namespace
} // namespace circuit::test::soak
