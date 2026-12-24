// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_assembly.hpp"
#include "structure_site.hpp"

namespace circuit::server::jigsaw {
Fossil fossil_settings(const StructureRegistry::Definition&, contracts::WorldShape);
std::optional<Assembly> fossil_piece(const contracts::VersionBundle&, const Catalog&, const Root&,
    contracts::ChunkPos, const gameplay::StructureSet::Member&, gameplay::LevelRandom&, const Sites&,
    const StructureFloor&, std::size_t& budget);
void thin_relief(contracts::ChunkPos, std::span<double>, const gameplay::StructureBox&, int bottom);
// Rigid pieces contribute at their own ground plane, sloping paths
// through the saved junctions. Read only the assembled layout.
void settlement_relief(contracts::ChunkPos, std::span<double>, const Assembly&, int bottom, Settlement::Relief);
} // namespace circuit::server::jigsaw
