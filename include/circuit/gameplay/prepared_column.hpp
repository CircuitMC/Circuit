// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

// All of a new column that follows from the seed and the preset alone. What
// depends on the running world, as the residents and their time of day, comes
// when the column is installed.
struct PreparedColumn {
    Terrain::Cells cells;
    Terrain::FluidUpdates fluids;
    Terrain::BlockEntities objects;

    // What the column holds, with an estimate for the contents of an object.
    [[nodiscard]] std::size_t bytes() const noexcept {
        return sizeof(PreparedColumn) + cells.capacity() * sizeof(Terrain::MaterialId) +
               fluids.capacity() * sizeof(Terrain::FluidUpdate) +
               objects.size() * (sizeof(Terrain::BlockEntities::value_type) + 256);
    }
};

} // namespace circuit::gameplay
