// SPDX-License-Identifier: AGPL-3.0-only
// Growth, support and movement of blocks against official recordings, under
// the newest rules, on the engine under test and on the oracle. Traces that
// roll loot tables run in content_tests with the official data packs.
#include "../oracle/fixture_executor.hpp"
#include "../support/engine_run.hpp"
#include "../support/newest_rules.hpp"
#include "../../src/gameplay/growth.hpp"
#include <circuit/evidence/content.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <map>
#include <sstream>

namespace {
using namespace circuit::test;
namespace fs = std::filesystem;
using Outcome = circuit::evidence::FixtureReport::Outcome;

// `more`: recordings that the default rules also run (tests/fixtures/harness*).
void compare(const char* release, const char* scenes = "growth", const std::vector<fs::path>& more = {}) {
    const fs::path directory = fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures" / scenes / release;
    std::size_t compared = 0;
    std::string failures;
    std::vector<fs::path> files;
    for (const auto& entry : sorted_entries({directory})) files.push_back(entry.path());
    for (const auto& path : more) files.push_back(fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures" / path);
    for (const auto& file : files) {
        auto trace = read_fixture(file);
        const auto biome = take_biome(trace);
        const auto level = take_level(trace);
        load_spawn(trace);
        // The harness records the overworld only: the Nether's lava was watched
        // by commands on the unmodified servers.
        require(trace.game_version == release && (trace.source == circuit::contracts::EvidenceSource::harness_trace
                || trace.source == circuit::contracts::EvidenceSource::controlled_experiment), "an official recording of this release");
        if (rolls_loot(trace)) continue;
        for (const bool reference : {false, true}) {
            const auto executor = newest_executor(reference ? circuit::oracle::oracle_engine_factory() : engine_under_test(), {}, {.biome = biome, .level = level});
            const auto r = circuit::evidence::evaluate_fixture(trace, executor);
            if (r.outcome != Outcome::passed)
                failures += std::format("\n{} on {}: {}", file.filename().string(), reference ? "the oracle" : "the engine", r.detail);
        }
        ++compared;
    }
    require(failures.empty(), failures);
    require(compared > 0, std::format("no traces for {}", release));
}

CIRCUIT_TEST("blocks grow, hold and fall as in the official recordings (1.21.8)") { compare("1.21.8"); }
CIRCUIT_TEST("blocks grow, hold and fall as in the official recordings (1.21.4)") { compare("1.21.4"); }

CIRCUIT_TEST("pale carpet walls lose support as recorded even with no block loot tables") {
    // Only the floor drops a carpet. Keep all the recorded entities and
    // random draws, with an empty data set in place of the official packs.
    const auto empty = [](const auto&) { return std::make_shared<circuit::gameplay::GameData>(); };
    for (const auto release : {"1.21.4", "1.21.8"}) {
        const auto trace = read_fixture(fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/growth" / release / "pale_carpet_walls.ctrace");
        for (const bool reference : {false, true}) {
            const auto executor = newest_executor(reference ? circuit::oracle::oracle_engine_factory() : engine_under_test(), empty);
            const auto report = circuit::evidence::evaluate_fixture(trace, executor);
            require(report.outcome == Outcome::passed, std::format("{} {} {}", release, reference ? "oracle" : "engine", report.detail));
        }
    }
}

// Fire in humid biomes, lava in the Nether and in the overworld, and the
// overworld's fire and lava under the newest rules.
CIRCUIT_TEST("fire and lava act by their biome and dimension as in the official recordings (1.21.8)") {
    compare("1.21.8", "growth_places", {"harness/lava_flow.ctrace", "harness/lava_edges.ctrace", "harness/lava_fire.ctrace", "harness/fire_netherrack.ctrace"});
}
CIRCUIT_TEST("fire and lava act by their biome and dimension as in the official recordings (1.21.4)") {
    compare("1.21.4", "growth_places", {"harness-1.21.4/lava_flow.ctrace", "harness-1.21.4/lava_edges.ctrace", "harness-1.21.4/fire_netherrack.ctrace"});
}

// What the newest rules added must not reach histories of the older ones.
CIRCUIT_TEST("the older rules leave the blocks that only the newest ones grow and drop") {
    // With each, what the report of the first difference must name: the block
    // that did not act, not some other failure of the trace.
    for (const auto& [name, about] : {std::pair{"chorus_growth", "chorus"}, std::pair{"vines_spread", "vine"}, std::pair{"lichen_spread", "glow_lichen"},
                                      std::pair{"meal_plants", "short_grass"}, std::pair{"offset_shapes", "entity probe"}, std::pair{"meal_bushes", "short_dry_grass"},
                                      std::pair{"pickle_spread", "in commands, observed 0"}, std::pair{"pale_carpet", "pale_moss_carpet"},
                                      std::pair{"concrete_wet", "concrete"}, std::pair{"concrete_checks", "concrete"}}) {
        const auto trace = read_fixture(fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/growth/1.21.8" / (std::string(name) + ".ctrace"));
        const auto r = circuit::evidence::evaluate_fixture(trace, circuit::evidence::engine_executor(engine_under_test()));
        require(r.outcome == Outcome::failed && r.detail.contains(about), std::format("{} under the default rules: {}", name, r.detail));
    }
}

// tests/fixtures/collision/plants-*.txt: whether each plant stays on every
// state, as both official servers report it (the columns the shared support
// table leaves out; evidence_tests.cpp compares the others).
CIRCUIT_TEST("leaf litter, cactus flowers and pitcher crops stand where both official servers keep them") {
    namespace registry = circuit::gameplay::registry;
    using circuit::gameplay::BlockState;
    const auto table = [](const char* file) {
        std::map<std::string, std::string> out;
        std::ifstream in(fs::path(CIRCUIT_SOURCE_DIR) / "tests/fixtures/collision" / file);
        for (std::string line; std::getline(in, line);)
            if (const auto space = line.find(' '); !line.empty() && line.front() != '#') out[line.substr(0, space)] = line.substr(space + 1);
        return out;
    };
    const auto newest = table("plants-1.21.8.txt"), older = table("plants-1.21.4-only.txt");
    std::size_t checked = 0;
    for (const std::string_view release : {"1.21.8", "1.21.4"})
        for (const auto& [column, name] : {std::pair{18u, "leaf_litter"}, std::pair{21u, "cactus_flower"}, std::pair{30u, "pitcher_crop"}}) {
            const auto block = registry::find_block(release, name);
            if (!block) continue; // 1.21.4 has only pitcher crops
            const auto plant = BlockState::registered(registry::block(*block).default_state);
            for (std::uint32_t wire = 0; wire < registry::wire_state_count(release); ++wire) {
                const auto state = registry::from_wire(release, static_cast<std::int32_t>(wire)).value();
                const auto notation = registry::notation(state);
                const auto row = [&](const auto& t) -> const std::string* {
                    for (const auto& k : {notation, notation.substr(0, notation.find('['))})
                        if (const auto it = t.find(k); it != t.end()) return &it->second;
                    return nullptr;
                };
                const auto* want = release == "1.21.4" ? row(older) : nullptr;
                if (!want) want = row(newest);
                require(want != nullptr, notation);
                const auto below = circuit::evidence::ContentMapping::for_game_version(release)->block(notation).value();
                const bool got = circuit::gameplay::detail::growth::stands_on(plant, below, release);
                require(((*want)[column] == '1') == got, std::format("{} {} on {}: Circuit {}", release, name, notation, got));
                ++checked;
            }
        }
    require(checked > 80'000, std::format("{} pairs", checked));
}
} // namespace
