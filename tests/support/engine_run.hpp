// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "engine_under_test.hpp"
#include <format>
#include <iostream>
#include <vector>

namespace circuit::test {

// A diagnostic oracle-only run already has its reference executor.
inline std::vector<SelectedEngine> harness_engines() {
    std::vector<SelectedEngine> engines{selected_engine()};
    if (engines.front().name != "oracle") engines.push_back({"oracle", oracle::oracle_engine_factory()});
    return engines;
}

// One matrix entry. Capture the inputs at the selected engine factory, not
// from the case name. A fixture can be rejected before it reaches the engine.
// Keep the run alive for all uses of its factory, including restores.
class EngineRun {
public:
    runtime::EngineFactory factory(SelectedEngine selected = selected_engine()) & {
        return [this, selected = std::move(selected)](const contracts::VersionBundle& bundle, std::uint64_t seed,
                                                   const runtime::EngineOptions& options, const gameplay::WorldDump* state) {
            auto engine = selected.make(bundle, seed, options, state);
            if (!engine) throw std::runtime_error("the selected engine returned no world");
            const auto inputs = std::format("{}\t{}\t{}\t{}", selected.name, bundle.id,
                                            options.data ? "official" : "none", seed);
            if (!inputs_.empty() && inputs_ != inputs) throw std::logic_error("engine inputs changed during a run");
            inputs_ = inputs;
            if (state) ++restores_;
            else ++starts_;
            return engine;
        };
    }

    void finish(std::string_view scenario, std::string_view result = "PASS") const {
        if (!starts_) throw std::runtime_error(std::format("{}: the selected engine was never started", scenario));
        report(scenario, result);
    }

    // Namespaced histories require an initial checkpoint even at tick zero.
    void finish_recovery(std::string_view scenario) const {
        if (starts_ || !restores_) throw std::logic_error("expected only restored worlds");
        report(scenario, "PASS");
    }

private:
    void report(std::string_view scenario, std::string_view result) const {
        if (std::getenv("CIRCUIT_TEST_TIMES") || std::getenv("CIRCUIT_ENGINE_RUNS"))
            std::cout << std::format("ENGINE_RUN\t{}\t{}\t{}\t{}\t{}\n", inputs_, scenario, result, starts_, restores_);
    }

    std::string inputs_;
    unsigned starts_{};
    unsigned restores_{};
};

} // namespace circuit::test
