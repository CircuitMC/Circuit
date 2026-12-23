// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_assembly.hpp"
#include "structure_site.hpp"
#include "trial_blocks.hpp"

namespace circuit::server::jigsaw {

enum class Gallery : std::uint8_t {
    bridge, crossroads, arches, landing, throne, entrance,
    hall, intersection, right, left, stairs, balcony, garden, broken, count
};
struct Fortress {
    std::optional<gameplay::BiomePopulation::Pool> monsters;
};

Root fortress_settings(const StructureRegistry::Definition&, unsigned ordinal);
std::optional<Assembly> fortress_layout(const Root&, contracts::ChunkPos, gameplay::LevelRandom&,
    const gameplay::StructureSet::Member&, const Sites&, std::size_t& budget);
contracts::BlockPos fortress_point(const Piece&, int x, int y, int z);
std::optional<contracts::BlockPos> fortress_device(const Piece&);
gameplay::Terrain::Handle fortresses(const contracts::VersionBundle&, gameplay::Terrain::Handle ground,
                                     const BiomeMap&, std::uint64_t seed, TrialPlan);
} // namespace circuit::server::jigsaw
