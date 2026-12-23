// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_program.hpp"
#include <circuit/gameplay/biome_population.hpp>
#include <set>

namespace circuit::server::jigsaw {

// A draw can rewrite several pool names together. All pieces in one
// start see the same result, independent of the traversal of columns.
struct TrialSettings {
    struct Choice {
        int weight{};
        std::map<std::string, std::string, std::less<>> targets;
    };
    struct Binding {
        int total{};
        std::vector<Choice> choices;
    };
    std::vector<Binding> bindings;
    unsigned ordinal{};
    contracts::WorldShape shape{};
    int padding{};
    bool buried{};
    // The ground anchor lies one block above the first piece's origin.
    std::optional<int> high_origin;
    using Category = gameplay::BiomePopulation::Category;
    std::array<bool, static_cast<unsigned>(Category::count)> suppress{};
};

struct TrialProcessors {
    struct Rule {
        std::string input;
        float probability{};
        std::uint32_t output{};
    };
    struct Cap {
        std::set<std::string, std::less<>> replaceable;
        std::uint32_t output{};
        std::string table;
        int limit{};
    };
    std::vector<Cap> caps;
    std::string id;
    std::vector<Rule> rules;
    std::set<std::string, std::less<>> preserved;
};

Root trial_settings(const StructureRegistry::Definition&, contracts::WorldShape, unsigned ordinal);
std::shared_ptr<const TrialProcessors> trial_processors(const contracts::VersionBundle&,
    const data::DataPacks&, const std::string& id, std::size_t& bytes);
} // namespace circuit::server::jigsaw
