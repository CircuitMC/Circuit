// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ship_template.hpp"
#include "structure_assembly.hpp"
#include "structure_site.hpp"

namespace circuit::server::jigsaw {
inline constexpr int ship_marker_y = 90;
std::optional<Assembly> ship_marker(contracts::ChunkPos, const gameplay::StructureSet::Member&, const Root&,
                                    gameplay::LevelRandom&, const Sites&, const StructureFloor&);
int ship_height(const Piece&, const Sites&, const StructureFloor&);
void move_ship(Piece&, int y);

// A clipped slice borrows its palette from the immutable catalogue. Only
// the loot seeds of chest markers inside this particular column are drawn.
struct ShipSlice {
    std::string id;
    unsigned ordinal{};
    Piece piece;
    unsigned palette{};
    std::vector<std::int64_t> loot;
    // Igloo pieces share one owner and stream. A cellar can extend
    // beyond the owner even when the shaft stays entirely inside it.
    contracts::ChunkPos owner{};
    unsigned section{};
    // The envelope of a cluster crosses gaps between buildings. A
    // reference in such a column has no cells and consumes no draws.
    bool reference_only{};
    enum class RuinCell : std::uint8_t { skip, keep, brush };
    std::vector<RuinCell> ruin_cells{};
};
using ShipSlices = std::vector<ShipSlice>;
using ShipPlan = std::function<ShipSlices(contracts::ChunkPos)>;
contracts::BlockPos ship_cell(const Piece&, contracts::BlockPos local);
void resolve_ships(std::uint64_t seed, contracts::ChunkPos target, const Sites&, const StructureFloor&, ShipSlices&);
gameplay::Terrain::Handle ships(const contracts::VersionBundle&, const Catalog&,
                               gameplay::Terrain::Handle ground, ShipPlan, gameplay::Terrain::InitialEntities = {},
                               std::uint64_t seed = 0);
} // namespace circuit::server::jigsaw
