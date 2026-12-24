// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_assembly.hpp"
#include "structure_site.hpp"

namespace circuit::server::jigsaw {
// Stream numbers follow the complete underground registry, including
// structures with no eligible biome in the current dimension.
using UndergroundOrder = std::map<std::string, unsigned, std::less<>>;
UndergroundOrder underground_order(const data::DataPacks&);
UndergroundOrder deep_order(const data::DataPacks&);
UndergroundOrder surface_order(const data::DataPacks&);
Root treasure_settings(const StructureRegistry::Definition&, unsigned ordinal);
std::optional<Assembly> treasure_marker(contracts::ChunkPos, const gameplay::StructureSet::Member&,
                                        const Root&, const Sites&, const StructureFloor&);
inline constexpr int treasure_marker_y = 90;

using TreasureDraw = std::function<std::optional<unsigned>(contracts::ChunkPos)>;
using TreasureHeight = std::function<int(contracts::ChunkPos)>;
struct BuriedTerrain {
    gameplay::Terrain::Handle ground;
    TreasureHeight height;
};
BuriedTerrain bury(const contracts::VersionBundle&, std::uint64_t seed, gameplay::Terrain::Handle, TreasureDraw);
} // namespace circuit::server::jigsaw
