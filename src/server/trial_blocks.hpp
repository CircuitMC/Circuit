// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_assembly.hpp"
#include <circuit/gameplay/terrain.hpp>

namespace circuit::server::jigsaw {
struct TrialSlice {
    unsigned ordinal;
    contracts::ChunkPos owner;
    unsigned section;
    Piece piece;
};
using TrialSlices = std::vector<TrialSlice>;
using TrialPlan = std::function<TrialSlices(contracts::ChunkPos)>;

gameplay::Terrain::Handle trials(const contracts::VersionBundle&, std::uint64_t seed, const Catalog&,
                                gameplay::Terrain::Handle ground, TrialPlan);
void encapsulate(contracts::ChunkPos, std::span<double>, const gameplay::StructureBox&, int bottom);
} // namespace circuit::server::jigsaw
