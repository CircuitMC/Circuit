// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_site.hpp"
#include "trial_blocks.hpp"

namespace circuit::server::jigsaw {
Root temple_settings(const StructureRegistry::Definition&, unsigned order, int surface);
std::optional<Assembly> temple_marker(const Root&, contracts::ChunkPos, gameplay::LevelRandom&,
    const gameplay::StructureSet::Member&, const Sites*, contracts::WorldShape, std::uint64_t seed);
void settle_temple(Piece&);
using FlatTemple = std::function<void(contracts::ChunkPos,std::span<TrialSlice>,gameplay::StructureBirth&)>;
FlatTemple flat_temples(const contracts::VersionBundle&, std::uint64_t, std::span<const gameplay::BlockState>);
gameplay::Terrain::Handle temples(const contracts::VersionBundle&, gameplay::Terrain::Handle,
                                 const BiomeMap&, std::uint64_t, TrialPlan);
} // namespace circuit::server::jigsaw
