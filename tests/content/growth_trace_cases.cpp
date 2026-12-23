// SPDX-License-Identifier: AGPL-3.0-only
// Official recordings of growth and support whose drops come from loot
// tables, under the newest rules with the operator's official jars. Without
// a jar nothing is compared (official_jar).
#include "../oracle/fixture_executor.hpp"
#include "../support/engine_run.hpp"
#include "../support/newest_rules.hpp"
#include "../../src/server/server_data.hpp"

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
} // namespace
