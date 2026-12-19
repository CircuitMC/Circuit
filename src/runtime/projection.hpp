// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/runtime/engine.hpp>
#include <array>
#include <vector>

namespace circuit::runtime::detail {

bool visible(contracts::TraceKind kind);
std::optional<gameplay::PlayerInventory> inventory(const gameplay::WorldDump& state, contracts::PlayerKey key);

// A clock-only tick can reuse the terrain, entities and pending queues.
// Keep the changed column keys in order for the two public projections.
struct ColumnReuse {
    bool same_payload{};
    std::vector<contracts::ChunkPos> inhabited;
};
using ColumnReuseByLevel = std::array<ColumnReuse, contracts::dimension_count>;
ChangeFeed project_changes(const gameplay::WorldDump& before, const gameplay::WorldDump& after,
                           const ColumnReuseByLevel& reuse);
PersistenceChanges project_persistence(const gameplay::WorldDump& before, const gameplay::WorldDump& after,
                                       const ColumnReuseByLevel& reuse);

} // namespace circuit::runtime::detail
