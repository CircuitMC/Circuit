// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_ruin.hpp"
#include <circuit/gameplay/random_sequence.hpp>

namespace circuit::server::jigsaw {
// A second layer may see solids placed lower down by an earlier
// layer of the same start. Never inspect a live or edited column.
using RuinSurface = std::map<contracts::BlockPos, bool>;
void resolve_ruin(std::uint64_t seed, contracts::ChunkPos target, const StructureFloor&,
                  const contracts::WorldShape&, ShipSlice&, RuinSurface&, gameplay::RandomSequence&);
bool valid_ruin_phase(const Assembly&, const gameplay::StructureStart&, const StructureFloor&,
                      const contracts::WorldShape&, std::size_t& remaining);
void ruin_actors(const contracts::VersionBundle&, std::uint64_t seed, contracts::ChunkPos,
                 const ShipSlices&, std::vector<gameplay::Entity>&);
} // namespace circuit::server::jigsaw
