// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/column_blocks.hpp>
#include <circuit/runtime/engine.hpp>
#include <array>
#include <memory>

namespace circuit::runtime {

// One simulation thread per world. The engine retains a copy of the bundle
// and owns its state. No test executor is linked into the runtime.
[[nodiscard]] EngineFactory strict_engine_factory();

// Same strict rules and outputs, retaining only the ordered events needed
// by the server. trace() is empty even on ticks with visible events.
[[nodiscard]] EngineFactory server_engine_factory();

// Capture a closed tick for storage. Invoking the result once, even after
// the engine has gone away, produces the same state as dump() at capture.
// The strict engine defers unpacking block palettes and sorting to the caller.
using Snapshot = std::move_only_function<gameplay::WorldDump()>;
[[nodiscard]] Snapshot snapshot(const Engine& engine);

// The same, but the state has no blocks: each level hands them out column by
// column, so that a save need not hold all of them unpacked. An engine that
// keeps no columns leaves the pointers empty and the blocks in the state.
struct PackedSnapshot {
    Snapshot state;
    std::array<std::shared_ptr<const gameplay::ColumnBlocks>, contracts::dimension_count> blocks{};
};
[[nodiscard]] PackedSnapshot packed_snapshot(const Engine& engine);
// The ticket selection for a later clean stop also advances on a skipped save.
[[nodiscard]] std::vector<gameplay::Ticket> saved_tickets(const Engine& engine);

// Create the initial cold columns for a new server world, before its
// startup commands. The caller persists the result before accepting play.
// The independent creation seed never advances a gameplay random stream.
[[nodiscard]] gameplay::WorldDump with_bonus_chest(const contracts::VersionBundle& bundle, std::uint64_t seed,
                                                    const EngineOptions& options, const gameplay::WorldDump& fresh,
                                                    std::int64_t creation_seed);

} // namespace circuit::runtime
