// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_fortress.hpp"

namespace circuit::server::jigsaw {
struct Monument {
    using Category = gameplay::BiomePopulation::Category;
    std::map<Category,gameplay::BiomePopulation::Pool> spawns;
    std::vector<std::string> surrounding;
    bool flat_allowed{};
};

struct Reef {
    // The three decks share a sparse 5 by 5 coordinate system. Keep the
    // order of the single rooms because their decoration uses a shared stream.
    enum Style : std::uint8_t { alcove, pillars, band, sponge, gallery, entrance, vault };
    struct Cell {
        std::uint8_t exits{}, group{};
        Style style{};
        bool door(int direction) const noexcept { return exits & (1u<<direction); }
    };
    std::array<Cell,64> rooms{};
    std::array<int,46> order{};
    int treasure{}, sea{};
    bool high_left{};
};

Root monument_settings(const StructureRegistry::Definition&, unsigned, const data::DataPacks&, std::string_view);
std::optional<Assembly> monument_layout(const Root&, contracts::ChunkPos, gameplay::LevelRandom&,
    const gameplay::StructureSet::Member&, const Sites*, contracts::WorldShape, std::size_t&);
using FlatReef = std::function<void(contracts::ChunkPos,std::span<TrialSlice>,gameplay::StructureBirth&)>;
FlatReef flat_monuments(const contracts::VersionBundle&,std::uint64_t,std::span<const gameplay::BlockState>);
gameplay::Terrain::Handle monuments(const contracts::VersionBundle&,gameplay::Terrain::Handle,
                                   const BiomeMap&,std::uint64_t,TrialPlan);
} // namespace circuit::server::jigsaw
