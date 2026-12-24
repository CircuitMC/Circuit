// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_assembly.hpp"
#include "structure_site.hpp"
#include "trial_blocks.hpp"

namespace circuit::server::jigsaw {
using FlatMines = std::function<void(contracts::ChunkPos, std::span<TrialSlice>, gameplay::StructureBirth&)>;
FlatMines flat_mineshafts(const contracts::VersionBundle&, std::uint64_t, std::span<const gameplay::BlockState>);
Root mine_settings(const StructureRegistry::Definition&,unsigned ordinal);
std::optional<Assembly> mine_layout(const Root&, contracts::ChunkPos, gameplay::LevelRandom&,
    const gameplay::StructureSet::Member&, const Sites*, contracts::WorldShape, std::size_t& budget);
gameplay::Terrain::Handle mineshafts(const contracts::VersionBundle&,gameplay::Terrain::Handle,
                                      const BiomeMap&,std::uint64_t,TrialPlan);
} // namespace circuit::server::jigsaw
