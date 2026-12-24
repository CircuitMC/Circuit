// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/runtime/engine.hpp>

namespace circuit::runtime {

// One simulation thread per world. The engine retains a copy of the bundle
// and owns its state. No test executor is linked into the runtime.
[[nodiscard]] EngineFactory strict_engine_factory();

// Same strict rules and outputs, retaining only the ordered events needed
// by the server. trace() is empty even on ticks with visible events.
[[nodiscard]] EngineFactory server_engine_factory();

// Create the initial cold columns for a new server world, before its
// startup commands. The caller persists the result before accepting play.
// The independent creation seed never advances a gameplay random stream.
[[nodiscard]] gameplay::WorldDump with_bonus_chest(const contracts::VersionBundle& bundle, std::uint64_t seed,
                                                    const EngineOptions& options, const gameplay::WorldDump& fresh,
                                                    std::int64_t creation_seed);

} // namespace circuit::runtime
