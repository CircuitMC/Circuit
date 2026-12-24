// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "feature_order.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <array>
#include <bitset>
#include <cstdint>
#include <string>
#include <vector>
#include <functional>
#include <circuit/gameplay/random_sequence.hpp>

namespace circuit::server {
struct BiomeMap;

void deposit_shape(gameplay::RandomSequence& source, contracts::BlockPos p, int size, bool scattered,
                   const std::function<void(int, int, int)>& visit);

// A placed underground feature, independent of the noise router's large
// iron and copper veins. The replacement table uses terrain palette IDs.
struct OreDeposit {
    std::array<gameplay::Terrain::MaterialId, gameplay::Terrain::material_limit> replace{};
    int count{1}, size{}, low{}, high{}, plateau{-1};
    float rarity{}, discard{};
    bool scattered{}, square{}, fixed{}, biome_filter{};
    // Empty when this feature is present in every possible biome.
    std::bitset<256> eligible;
};

[[nodiscard]] gameplay::Terrain::Sample place_ores(
    gameplay::Terrain::Sample substrate, contracts::WorldShape shape, std::uint64_t seed,
    std::vector<OreDeposit> deposits, const BiomeMap& biomes, std::uint8_t cave_air = 0);

[[nodiscard]] std::vector<OreDeposit> read_ores(
    const contracts::VersionBundle&, const data::DataPacks&, const FeatureSchedule& schedule,
    std::vector<std::string>& materials);

} // namespace circuit::server
