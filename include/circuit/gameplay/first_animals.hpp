// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/biome_population.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <cstdint>
#include <functional>
#include <vector>

namespace circuit::gameplay {

// The animals a new column of generated terrain is born with. Interface
// between the generator, which owns the finished column, and spawning,
// which owns the choice. No implementation yet.
//
// Recorded on both official servers in 1024 new columns of seed 179:
// - The animals are there in the tick the column becomes ready, also with
//   doMobSpawning false and without players.
// - 45 of the 57 columns that got animals on both releases got the same
//   ones at the same places. The choice depends on the world seed and the
//   column, not on the random of the level or the order of loading.
// - Members stand on block corners, moved inwards where the body would
//   leave its column. A column can get more than one group.
struct FirstAnimal {
    EntityKind kind{};
    contracts::Vec3 feet;
    float yaw{};
    bool baby{};
    bool operator==(const FirstAnimal&) const = default;
};

// What the choice reads of the finished column. Light and blocks are those
// before any simulation of the column.
struct FirstAnimalGround {
    std::function<BlockState(contracts::BlockPos)> block;
    std::function<int(int x, int z)> surface; // first free cell above the motion blocking blocks
    std::function<int(contracts::BlockPos)> light;
};

// `population` is that of the biome at the column's surface. The generator
// calls this once for a new column, after its features, and hands the result
// to the level with the column. A reload does not call it again.
using FirstAnimals = std::vector<FirstAnimal> (*)(std::int64_t world_seed, contracts::ChunkPos column,
                                                  const BiomePopulation& population, const FirstAnimalGround& ground,
                                                  int protocol);

} // namespace circuit::gameplay
