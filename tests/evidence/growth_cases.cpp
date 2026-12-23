// SPDX-License-Identifier: AGPL-3.0-only
// Growth, support and movement of blocks against official recordings, under
// the newest rules, on the engine under test and on the oracle. Traces that
// roll loot tables run in content_tests with the official data packs.
#include "../oracle/fixture_executor.hpp"
#include "../support/engine_run.hpp"
#include "../support/newest_rules.hpp"

namespace {
using namespace circuit::test;
namespace fs = std::filesystem;
using Outcome = circuit::evidence::FixtureReport::Outcome;

void compare(const char* release) {
    const fs::path directory = fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/growth" / release;
    std::size_t compared = 0;
    std::string failures;
    for (const auto& entry : sorted_entries({directory})) {
        const auto trace = read_fixture(entry.path());
        require(trace.game_version == release && trace.source == circuit::contracts::EvidenceSource::harness_trace, "an official recording of this release");
        if (rolls_loot(trace)) continue;
        for (const bool reference : {false, true}) {
            const auto executor = newest_executor(reference ? circuit::oracle::oracle_engine_factory() : engine_under_test());
            const auto r = circuit::evidence::evaluate_fixture(trace, executor);
            if (r.outcome != Outcome::passed)
                failures += std::format("\n{} on {}: {}", entry.path().filename().string(), reference ? "the oracle" : "the engine", r.detail);
        }
        ++compared;
    }
    require(failures.empty(), failures);
    require(compared > 0, std::format("no traces for {}", release));
}

CIRCUIT_TEST("blocks grow, hold and fall as in the official recordings (1.21.8)") { compare("1.21.8"); }
CIRCUIT_TEST("blocks grow, hold and fall as in the official recordings (1.21.4)") { compare("1.21.4"); }

// What the newest rules added must not reach histories of the older ones.
CIRCUIT_TEST("the older rules leave the blocks that only the newest ones grow and drop") {
    for (const auto name : {"chorus_growth", "vines_spread", "lichen_spread", "meal_plants", "offset_shapes"}) {
        const auto trace = read_fixture(fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/growth/1.21.8" / (std::string(name) + ".ctrace"));
        const auto r = circuit::evidence::evaluate_fixture(trace, circuit::evidence::engine_executor(engine_under_test()));
        require(r.outcome == Outcome::failed, std::format("{} under the default rules: {}", name, r.detail));
    }
}
} // namespace
