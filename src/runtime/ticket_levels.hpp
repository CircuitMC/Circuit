// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <map>
#include <span>

namespace circuit::runtime::detail {

using ColumnLevels = std::map<contracts::ChunkPos, gameplay::ChunkLevels>;

// Both ticket lists are sorted by global id. The result includes departures
// at unloaded_level. Supply the loaded columns on the first tick after restore
// and any temporary borders whose one-tick hold ends in this pass.
ColumnLevels affected_levels(contracts::DimensionId dimension, std::span<const gameplay::Ticket> before,
                             std::span<const gameplay::Ticket> after, const ColumnLevels* restored = nullptr,
                             std::span<const contracts::ChunkPos> expiring = {});

} // namespace circuit::runtime::detail
