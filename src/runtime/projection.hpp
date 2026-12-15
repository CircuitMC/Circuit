// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/runtime/engine.hpp>
#include <array>

namespace circuit::runtime::detail {

bool visible(contracts::TraceKind kind);
std::optional<gameplay::PlayerInventory> inventory(const gameplay::WorldDump& state, contracts::PlayerKey key);

// Reuse covers column contents only. World settings, level clocks, random
// streams and presences still need their normal comparison every tick.
using UnchangedColumns = std::array<bool, contracts::dimension_count>;
ChangeFeed project_changes(const gameplay::WorldDump& before, const gameplay::WorldDump& after,
                           const UnchangedColumns& unchanged);
PersistenceChanges project_persistence(const gameplay::WorldDump& before, const gameplay::WorldDump& after,
                                       const UnchangedColumns& unchanged);

} // namespace circuit::runtime::detail
