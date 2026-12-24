// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_city.hpp"

namespace circuit::server::jigsaw {
struct Mansion {
    std::map<std::string,unsigned,std::less<>> index;
    bool flower_room{};
};
Root mansion_settings(const StructureRegistry::Definition&,unsigned,const contracts::VersionBundle&,
                      const data::DataPacks&,std::size_t&);
std::optional<Assembly> mansion_layout(const Root&,contracts::ChunkPos,gameplay::LevelRandom&,
    const gameplay::StructureSet::Member&,const Sites&,std::size_t&);
gameplay::Terrain::Handle mansions(const contracts::VersionBundle&,gameplay::Terrain::Handle,const BiomeMap&,
                                  std::uint64_t,TrialPlan,const Catalog&);
} // namespace circuit::server::jigsaw
