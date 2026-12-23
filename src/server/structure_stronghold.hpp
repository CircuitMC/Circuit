// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_assembly.hpp"
#include "structure_site.hpp"
#include "trial_blocks.hpp"

namespace circuit::server::jigsaw {

Root stronghold_settings(const StructureRegistry::Definition&, unsigned ordinal);
std::optional<Assembly> stronghold_layout(const Root&, contracts::ChunkPos, std::uint64_t,
    const gameplay::StructureSet::Member&, const Sites*, contracts::WorldShape, std::size_t& budget);
using FlatHolds = std::function<void(contracts::ChunkPos,std::span<const gameplay::BlockState>,
                                     std::span<TrialSlice>,gameplay::StructureBirth&)>;
FlatHolds flat_strongholds(const contracts::VersionBundle&, std::uint64_t);
gameplay::Terrain::Handle strongholds(const contracts::VersionBundle&, gameplay::Terrain::Handle,
                                      const BiomeMap&, std::uint64_t, TrialPlan);
} // namespace circuit::server::jigsaw
