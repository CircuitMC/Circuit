// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/prepared_column.hpp>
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
    // The same from a column that the terrain, or an equal one, has prepared.
    GeneratedColumn(const Terrain&, const PreparedColumn&, contracts::ChunkPos, RuleContext&);

private:
    // What the running world decides: the residents and whether all loot opens.
    void settle(const Terrain&, contracts::ChunkPos, RuleContext&);
};

void check_structure_loot(const GameData*, const StructureBirth&);
} // namespace circuit::gameplay
