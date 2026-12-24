// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_assembly.hpp"
#include "structure_site.hpp"
#include <circuit/gameplay/biome_population.hpp>
#include <array>

namespace circuit::server::jigsaw {
struct Hut {
    struct Tile {
        contracts::BlockPos offset;
        gameplay::BlockState state;
    };
    // Orientations use the saved O field, not template rotation names.
    std::array<std::vector<Tile>, 4> tiles{};
    bool black_cats{};
    gameplay::BiomePopulation overrides{};
};
[[nodiscard]] Root hut_settings(const contracts::VersionBundle&, const data::DataPacks&,
    const StructureRegistry::Definition&, const std::string& name, unsigned ordinal, std::size_t& cells);
[[nodiscard]] std::optional<Assembly> hut_marker(contracts::ChunkPos, const gameplay::StructureSet::Member&,
    const Root&, gameplay::LevelRandom&, const Sites&);
void settle_hut(Piece&, const Sites&);
void place_hut(const Piece&, gameplay::StructureBirth&, std::size_t& cells);
void add_residents(const contracts::VersionBundle&, std::uint64_t seed, const Piece&, unsigned ordinal,
    std::int64_t day_time, std::vector<gameplay::Entity>& out);
} // namespace circuit::server::jigsaw
