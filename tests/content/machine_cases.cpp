// SPDX-License-Identifier: AGPL-3.0-only
// What the two official servers did with machines and with the bodies that
// blocks push, carry, hold and hear, on the rules of the live server: every
// trace of tests/fixtures/machines (1.21.8) and machines-1.21.4, in the oracle
// and in the engine under test, there also stopped and started from its
// checkpoint again and again. The directories named after a built-in experiment
// hold what the servers did with that experiment switched on. The traces of
// tests/fixtures/harness run on the rule set of their recordings instead
// (content_tests.cpp).
#include "../../src/server/fixture_commands.hpp"
#include "../../src/server/server_data.hpp"
#include "../oracle/fixture_executor.hpp"
#include "../support/check.hpp"
#include "../support/engine_run.hpp"
#include "../support/fixture_parts.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/evidence/fixture_runner.hpp>
#include <circuit/evidence/trace_format.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <filesystem>
#include <format>
#include <fstream>

namespace {
using namespace circuit;
using namespace circuit::test;

std::string text(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

gameplay::WorldDump stored_and_read(const contracts::VersionBundle& bundle, std::uint64_t seed, gameplay::WorldDump state) {
    const auto bytes = storage::encode_checkpoint({std::string(bundle.id), std::string(bundle.rules->id), seed, std::move(state), {}});
    auto back = storage::decode_checkpoint(bytes);
    require(back.has_value(), back ? "" : "the checkpoint is refused: " + back.error());
    return std::move(back->state);
}

void run_part(const char* variable, const char* bundle_id, const char* directory, std::size_t part, std::size_t parts = fixture_parts,
              const char* experiment = "") {
    const auto* jar = official_jar(variable);
    if (!jar || !*jar) return;
    const auto& bundle = **contracts::BundleRegistry::select_for_replay(bundle_id, contracts::portal_rules);
    const auto loaded = *experiment ? server::load_experimental_server_data(bundle, {jar, {}}, experiment)
                                    : server::load_server_data(bundle, {jar, {}});
    require(loaded.has_value(), loaded ? "" : loaded.error());
    const evidence::DataSource packs = [&bundle, game = loaded->game](const contracts::VersionBundle& requested) {
        require(requested.id == bundle.id && game, "data packs must match the fixture bundle");
        return game;
    };
    const evidence::FixtureOptions options{server::fixture_commands(), contracts::portal_rules};
    const auto all = sorted_entries({std::filesystem::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures" / directory});
    require(!all.empty(), std::format("no traces in {}", directory));
    std::string failures; // of every trace, not only of the first
    for (const auto& entry : part_of(all, part, parts)) try {
        const auto trace = evidence::parse_fixture(text(entry.path()));
        require(trace.has_value(), entry.path().string());
        const auto name = std::format("{}/{}", directory, entry.path().filename().string());
        const auto passes = [&](const evidence::ExecutorFactory& executor, std::string_view what) {
            const auto r = evidence::evaluate_fixture(*trace, executor, options);
            require(r.outcome == evidence::FixtureReport::Outcome::passed, std::format("{} ({}): {}", name, what, r.detail));
        };
        passes(oracle::oracle_executor(packs), "oracle");
        EngineRun run;
        passes(evidence::engine_executor(run.factory(), packs), "engine");
        passes(evidence::engine_executor(run.factory(), packs, {13, stored_and_read}), "engine, stopped and started every 13 ticks");
        run.finish_recovery(name); // the live rules name their entities, so every world starts from a state
    } catch (const std::exception& e) {
        failures += std::format("\n{}: {}", entry.path().filename().string(), e.what());
    }
    require(failures.empty(), failures);
}

CIRCUIT_TEST("machines run as on the official 1.21.8 server, part 1") { run_part("CIRCUIT_VANILLA_JAR_1_21_8", "java-1.21.8", "machines", 0); }
CIRCUIT_TEST("machines run as on the official 1.21.8 server, part 2") { run_part("CIRCUIT_VANILLA_JAR_1_21_8", "java-1.21.8", "machines", 1); }
CIRCUIT_TEST("machines run as on the official 1.21.8 server, part 3") { run_part("CIRCUIT_VANILLA_JAR_1_21_8", "java-1.21.8", "machines", 2); }
CIRCUIT_TEST("machines run as on the official 1.21.8 server, part 4") { run_part("CIRCUIT_VANILLA_JAR_1_21_8", "java-1.21.8", "machines", 3); }
CIRCUIT_TEST("machines run as on the official 1.21.4 server, part 1") { run_part("CIRCUIT_VANILLA_JAR_1_21_4", "java-1.21.4", "machines-1.21.4", 0); }
CIRCUIT_TEST("machines run as on the official 1.21.4 server, part 2") { run_part("CIRCUIT_VANILLA_JAR_1_21_4", "java-1.21.4", "machines-1.21.4", 1); }
CIRCUIT_TEST("machines run as on the official 1.21.4 server, part 3") { run_part("CIRCUIT_VANILLA_JAR_1_21_4", "java-1.21.4", "machines-1.21.4", 2); }
CIRCUIT_TEST("machines run as on the official 1.21.4 server, part 4") { run_part("CIRCUIT_VANILLA_JAR_1_21_4", "java-1.21.4", "machines-1.21.4", 3); }

CIRCUIT_TEST("circuits run as on the official servers with the redstone experiments") {
    run_part("CIRCUIT_VANILLA_JAR_1_21_8", "java-1.21.8", "machines-redstone_experiments", 0, 1, "redstone_experiments");
    run_part("CIRCUIT_VANILLA_JAR_1_21_4", "java-1.21.4", "machines-1.21.4-redstone_experiments", 0, 1, "redstone_experiments");
}
CIRCUIT_TEST("minecarts run as on the official servers with the minecart improvements") {
    run_part("CIRCUIT_VANILLA_JAR_1_21_8", "java-1.21.8", "machines-minecart_improvements", 0, 1, "minecart_improvements");
    run_part("CIRCUIT_VANILLA_JAR_1_21_4", "java-1.21.4", "machines-1.21.4-minecart_improvements", 0, 1, "minecart_improvements");
}

CIRCUIT_TEST("falling minecarts retain their pitch across a checkpoint without player rules") {
    // The first falling cart of c_minecart_ground moves horizontally while
    // gaining downward speed. Save before it can land.
    const auto cart = evidence::parse_summon("summon minecraft:minecart 0.5 4 0.5 {Motion:[0.6d,0.0d,0.05d]}").value();
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) for (bool persistent : {false, true}) {
        const auto& bundle = persistent ? **contracts::BundleRegistry::select_for_replay(version, contracts::identity_rules)
                                        : **contracts::BundleRegistry::select_for_simulation(version);
        gameplay::WorldDump fresh;
        fresh.next_entity_id = 1;
        fresh.entity_namespace = entity::Uuid{1, 2};
        for (bool improved : {false, true}) {
            const auto game = std::make_shared<gameplay::GameData>();
            game->minecart_improvements = improved;
            runtime::EngineOptions options;
            options.data = game;
            const auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 0, options, persistent ? &fresh : nullptr);
            oracle->advance({{1, contracts::AddTicket{1, {}, 1}}});
            oracle->advance({{2, cart}});
            oracle->advance({});
            const auto state = oracle->dump();
            const auto& cars = state.overworld().entities;
            require(cars.size() == 1 && (cars.front().minecart().pitch != 0) == improved, "only the experiment tilts the cart");
            const auto back = stored_and_read(bundle, 0, state);
            require(back == state, "checkpoint keeps the tilt and velocity");
            const auto resumed = restore_engine(bundle, 0, back, options);
            oracle->advance({});
            resumed->advance({});
            require(oracle->dump() == resumed->dump() && oracle->trace() == resumed->trace(), "same next turn after recovery");
        }
    }
}
} // namespace
