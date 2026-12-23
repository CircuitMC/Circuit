// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_ship.hpp"

namespace circuit::server::jigsaw {
Root ruin_settings(const contracts::VersionBundle&, const data::DataPacks&, const StructureRegistry::Definition&,
                   unsigned ordinal, std::size_t& remaining,
                   std::map<std::string, std::shared_ptr<const Hull>>& resources);
contracts::BlockPos ruin_cell(const Piece&, contracts::BlockPos local);
std::optional<Assembly> ruin_marker(contracts::ChunkPos, const gameplay::StructureSet::Member&, const Root&,
                                    gameplay::LevelRandom&, const Sites&, const StructureFloor&);
} // namespace circuit::server::jigsaw
