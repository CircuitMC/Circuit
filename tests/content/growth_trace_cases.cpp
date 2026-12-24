// SPDX-License-Identifier: AGPL-3.0-only
// Official recordings of growth and support whose drops come from loot
// tables, under the newest rules with the operator's official jars. Without
// a jar nothing is compared (official_jar).
#include "../oracle/fixture_executor.hpp"
#include "../support/engine_run.hpp"
#include "../support/newest_rules.hpp"
#include "../../src/server/feature_program.hpp"
#include "../../src/server/server_data.hpp"
#include <map>
#include <tuple>

namespace {
using namespace circuit;
using namespace circuit::test;
namespace fs = std::filesystem;

void compare(const char* release, const char* bundle_id, const char* variable) {
    const char* jar = official_jar(variable);
    if (!jar || !*jar) return;
    const auto& bundle = **contracts::BundleRegistry::find(bundle_id);
    const auto loaded = server::load_server_data(bundle, {jar, {}});
    require(loaded.has_value(), loaded ? "" : loaded.error());
    const evidence::DataSource packs = [game = loaded->game](const contracts::VersionBundle&) { return game; };
    std::size_t compared = 0;
    std::string failures;
    for (const auto& entry : sorted_entries({fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/growth" / release})) {
        const auto trace = read_fixture(entry.path());
        if (!rolls_loot(trace)) continue;
        for (const bool reference : {false, true}) {
            const auto r = evidence::evaluate_fixture(
                trace, newest_executor(reference ? oracle::oracle_engine_factory() : engine_under_test(), packs));
            if (r.outcome != evidence::FixtureReport::Outcome::passed)
                failures += std::format("\n{} on {}: {}", entry.path().filename().string(), reference ? "the oracle" : "the engine", r.detail);
        }
        ++compared;
    }
    require(failures.empty(), failures);
    require(compared > 0, std::format("no traces for {}", release));
}

CIRCUIT_TEST("blocks lose their support as in the official recordings, with their drops (1.21.8)") {
    compare("1.21.8", "java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8");
}
CIRCUIT_TEST("blocks lose their support as in the official recordings, with their drops (1.21.4)") {
    compare("1.21.4", "java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4");
}

// What a recording leaves: every cell it changes as it stands after the last
// tick, in place of the single changes. The official servers write a tree's
// leaves with a passing distance and settle them in block ticks; Circuit
// writes the final one at once.
evidence::Fixture settled(evidence::Fixture f) {
    std::map<std::tuple<int, int, int>, evidence::Observed> last;
    for (const auto& c : f.recorded_changes) last[{c.pos.x, c.pos.y, c.pos.z}].value = c.after;
    f.recorded_changes.clear();
    f.changes = evidence::ChangeMode::none;
    for (const auto& [cell, state] : last)
        f.block_probes.push_back({f.ticks, {std::get<0>(cell), std::get<1>(cell), std::get<2>(cell)}, state, 0});
    return f;
}

void compare_features(const char* release, const char* bundle_id, const char* variable) {
    const char* jar = official_jar(variable);
    if (!jar || !*jar) return;
    const auto loaded = server::load_server_data(**contracts::BundleRegistry::find(bundle_id), {jar, {}});
    require(loaded.has_value(), loaded ? "" : loaded.error());
    require(loaded->game->growths.size() == server::features::grown.size(), "Circuit places every feature that grows");
    const evidence::DataSource packs = [game = loaded->game](const contracts::VersionBundle&) { return game; };
    std::size_t compared = 0;
    std::string failures;
    for (const auto& entry : sorted_entries({fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/growth_features" / release})) {
        auto trace = settled(read_fixture(entry.path()));
        const auto biome = take_biome(trace);
        require(!trace.rng.empty() && !trace.block_probes.empty(), "a recording that draws and changes blocks");
        for (const bool reference : {false, true}) {
            const auto r = evidence::evaluate_fixture(
                trace, newest_executor(reference ? oracle::oracle_engine_factory() : engine_under_test(), packs, biome));
            if (r.outcome != evidence::FixtureReport::Outcome::passed)
                failures += std::format("\n{} on {}: {}", entry.path().filename().string(), reference ? "the oracle" : "the engine", r.detail);
        }
        ++compared;
    }
    require(failures.empty(), failures);
    require(compared > 0, std::format("no traces for {}", release));
}

CIRCUIT_TEST("saplings, fungi and bone meal grow the official features (1.21.8)") {
    compare_features("1.21.8", "java-1.21.8", "CIRCUIT_VANILLA_JAR_1_21_8");
}

CIRCUIT_TEST("saplings, fungi and bone meal grow the official features (1.21.4)") {
    compare_features("1.21.4", "java-1.21.4", "CIRCUIT_VANILLA_JAR_1_21_4");
}
} // namespace
