// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/structure_program.hpp>
#include <circuit/protocol/nbt.hpp>

namespace circuit::server::jigsaw {

bool equivalent(const protocol::nbt::Tag&, const protocol::nbt::Tag&);

std::expected<gameplay::PendingStructureColumn, std::string> initial_column(
    const contracts::VersionBundle&, contracts::ChunkPos, protocol::nbt::Tag starts,
    contracts::DimensionId level = contracts::DimensionId::overworld);

bool empty_start(const contracts::VersionBundle&, contracts::DimensionId,
                 contracts::ChunkPos, const gameplay::PendingStructureColumn&);

std::expected<gameplay::StructureBirth, std::string> continue_column(
    const gameplay::StructureProgram&, const contracts::VersionBundle&, std::string_view biome,
    contracts::ChunkPos, const gameplay::PendingStructureColumn&, const gameplay::StructureProgram::Existing&,
    std::span<const gameplay::BlockState> layers, const gameplay::Terrain* profile = nullptr,
    const gameplay::ColumnStructures* unplaced = nullptr);

} // namespace circuit::server::jigsaw
