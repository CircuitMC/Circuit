// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "portal_paint.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace circuit::server::jigsaw {

struct SurfaceEdit {
    gameplay::BlockState state;
    gameplay::DeferredLoot loot;
    std::shared_ptr<const gameplay::BlockEntity> object{};
};
using SurfaceEdits = std::map<contracts::BlockPos, SurfaceEdit>;

inline contracts::BlockPos portal_center(const gameplay::StructureBox& bounds) {
    const auto& [a,b] = bounds;
    return {a.x + (b.x-a.x+1)/2, a.y, a.z + (b.z-a.z+1)/2};
}

// A portal decorates from the column containing the centre of its box.
// Its rock cover and vines may also touch a column with no reference.
inline bool portal_affects(const gameplay::StructureBox& bounds, contracts::ChunkPos target, int reach = 0) {
    const auto pos = chunk_of(portal_center(bounds));
    return pos.x >= target.x-reach-1 && pos.x <= target.x+reach+1 &&
           pos.z >= target.z-reach-1 && pos.z <= target.z+reach+1;
}

void portal_blocks(const PortalPaint&, std::uint64_t seed, contracts::ChunkPos,
                   const gameplay::Terrain&, const gameplay::Terrain::Cells&,
                   std::span<const ShipSlice>, SurfaceEdits&, std::size_t& budget);
} // namespace circuit::server::jigsaw
