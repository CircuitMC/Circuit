// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {
struct StructureBirth;

// Resolve the actual loot seeds before either engine publishes a column.
// Plain terrain sampling for a compact save needs no live loot tables.
struct GeneratedColumn {
    Terrain::Cells cells;
    Terrain::FluidUpdates fluids;
    Terrain::BlockEntities objects;
    std::vector<Entity> residents;

    GeneratedColumn(const Terrain&, contracts::ChunkPos, RuleContext&);
};

void check_structure_loot(const GameData*, const StructureBirth&);
} // namespace circuit::gameplay
