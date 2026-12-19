// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/version.hpp>
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace circuit::server {

// The same digest is used on the wire and when resolving the biome at a block.
[[nodiscard]] std::int64_t hashed_world_seed(std::uint64_t seed);

// Input is a six-by-six window per vertical quart, starting four blocks
// west and north of the column. Output uses the same Y,Z,X order as terrain.
[[nodiscard]] std::vector<std::uint8_t> block_biomes(
    contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t hashed_seed,
    std::span<const std::uint8_t> window);

// Sample only one altitude per horizontal cell. Heights are offsets
// from min_y, in Z,X order. The input window is the same as above.
[[nodiscard]] std::array<std::uint8_t, 256> height_biomes(
    contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t hashed_seed,
    std::span<const std::uint8_t> window, std::span<const std::uint16_t, 256> heights);

} // namespace circuit::server
