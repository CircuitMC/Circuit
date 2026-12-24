// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_program.hpp"
#include <circuit/gameplay/terrain.hpp>

namespace circuit::server {
using StructureEdits = std::function<std::expected<gameplay::StructureBirth, std::string>(contracts::ChunkPos)>;
std::vector<gameplay::BlockState> structure_palette(const gameplay::Terrain&, const jigsaw::Catalog&);
gameplay::Terrain::Handle overlay_structures(const contracts::VersionBundle&, gameplay::Terrain::Handle,
    std::vector<gameplay::BlockState> palette, StructureEdits render,
    gameplay::Terrain::InitialEntities residents = {});
} // namespace circuit::server
