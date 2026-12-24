// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_assembly.hpp"
#include "structure_settlement.hpp"
#include <circuit/gameplay/terrain.hpp>

namespace circuit::server::features { class Window; }
namespace circuit::server::jigsaw {
struct SettlementSlice {
    unsigned ordinal;
    contracts::ChunkPos owner;
    unsigned section;
    Piece piece;
    // The processor's reference is shared by all pieces of this start.
    contracts::BlockPos reference;
};
using SettlementSlices = std::vector<SettlementSlice>;
using SettlementPlan = std::function<SettlementSlices(contracts::ChunkPos)>;

gameplay::Terrain::Handle settlements(const contracts::VersionBundle&, const data::DataPacks&,
    const BiomeMap&, std::uint64_t seed, const Catalog&, gameplay::Terrain::Handle, SettlementPlan, unsigned stage = 4);
void settlement_birth(gameplay::Entity&, std::int64_t day_time);
void check_settlement_population(const contracts::VersionBundle&, const SettlementElement::Part&);
void populate_settlement(const contracts::VersionBundle&, features::Window&,
    const SettlementSlice&, const SettlementElement::Part&, unsigned part_index,
    contracts::DimensionId level, unsigned stage);
} // namespace circuit::server::jigsaw
