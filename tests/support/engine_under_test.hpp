// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
// The engine the test programs run their worlds on, behind runtime::Engine.
// Direct runs can select the independent reference for diagnosis. Full
// gates require strict. Differential tests construct the reference directly.
#include "../oracle/oracle_engine.hpp"
#include <circuit/runtime/strict.hpp>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace circuit::test {

struct SelectedEngine {
    std::string_view name;
    runtime::EngineFactory make;
};

// The factory and its report identity come from the same selection.
inline SelectedEngine selected_engine() {
    const char* name = std::getenv("CIRCUIT_ENGINE");
    if (!name || !*name || std::string_view(name) == "strict") return {"strict", runtime::strict_engine_factory()};
    if (std::string_view(name) == "oracle") return {"oracle", oracle::oracle_engine_factory()};
    throw std::invalid_argument("CIRCUIT_ENGINE: unknown engine " + std::string(name) + " (known: strict, oracle)");
}

inline runtime::EngineFactory engine_under_test() { return selected_engine().make; }

// A new world on the engine under test.
inline std::unique_ptr<runtime::Engine> make_engine(const contracts::VersionBundle& bundle, std::uint64_t seed,
                                                    const runtime::EngineOptions& options = {}) {
    return engine_under_test()(bundle, seed, options, nullptr);
}
// The engine under test continuing from a state; std::invalid_argument for a
// state the rules never produce.
inline std::unique_ptr<runtime::Engine> restore_engine(const contracts::VersionBundle& bundle, std::uint64_t seed,
                                                       const gameplay::WorldDump& state, const runtime::EngineOptions& options = {}) {
    return engine_under_test()(bundle, seed, options, &state);
}

} // namespace circuit::test
