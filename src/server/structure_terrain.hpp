// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/structure_program.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::jigsaw {

// Caller has validated all section positions, list sizes and biome
// containers. A null placement selects the earlier, undecorated stage.
bool stored_terrain(const contracts::VersionBundle&, contracts::ChunkPos, const protocol::nbt::Tag& root,
                    std::span<const gameplay::BlockState> layers, const gameplay::StructureBirth* placement,
                    contracts::DimensionId dimension, const gameplay::Terrain* profile);

} // namespace circuit::server::jigsaw
