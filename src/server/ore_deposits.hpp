// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace circuit::server {

// A placed underground feature, independent of the noise router's large
// iron and copper veins. The replacement table uses terrain palette IDs.
struct OreDeposit {
    std::array<std::uint8_t, 256> replace{};
    int count{1}, size{}, low{}, high{}, plateau{-1};
    float rarity{}, discard{};
    bool scattered{}, square{}, fixed{};
};

[[nodiscard]] gameplay::Terrain::Sample place_ores(
    gameplay::Terrain::Sample substrate, contracts::WorldShape shape, std::uint64_t seed,
    std::vector<OreDeposit> deposits);

[[nodiscard]] std::vector<OreDeposit> read_ores(
    const contracts::VersionBundle&, const data::DataPacks&, const std::vector<std::string>& ids,
    std::vector<std::string>& materials);

} // namespace circuit::server
