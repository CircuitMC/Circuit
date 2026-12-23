// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "settlement_data.hpp"
#include "structure_site.hpp"
#include "trial_blocks.hpp"

namespace circuit::server::jigsaw {
struct Hall {
    struct Marker {
        contracts::BlockPos offset;
        std::string name;
    };
    std::shared_ptr<const SettlementSource> source;
    std::vector<Marker> markers;
};
std::shared_ptr<const Hall> load_hall(const contracts::VersionBundle&,const data::DataPacks&,
                                      const std::string&,std::size_t&);
Root city_settings(const StructureRegistry::Definition&,unsigned,const contracts::VersionBundle&,
                   const data::DataPacks&,std::size_t&);
std::optional<Assembly> city_layout(const Root&,contracts::ChunkPos,gameplay::LevelRandom&,
    const gameplay::StructureSet::Member&,const Sites&,std::size_t&);
gameplay::Terrain::Handle cities(const contracts::VersionBundle&,gameplay::Terrain::Handle,const BiomeMap&,
                                std::uint64_t,TrialPlan,const Catalog&);
} // namespace circuit::server::jigsaw
