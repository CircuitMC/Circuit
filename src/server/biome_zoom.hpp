// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/biome_zoom.hpp>
#include <circuit/runtime/biome_seed.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace circuit::server {

using runtime::hashed_world_seed;

// Input is a six-by-six window per vertical quart, starting four blocks
// west and north of the column. Output uses the same Y,Z,X order as terrain.
[[nodiscard]] std::vector<std::uint8_t> block_biomes(
    contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t hashed_seed,
    std::span<const std::uint8_t> window);

// A single candidate inside the column, in local horizontal coordinates
// and absolute block Y. Use the same jittered sites as the full column.
[[nodiscard]] std::uint8_t block_biome(contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t hashed_seed,
                                       std::span<const std::uint8_t> window, int x, int y, int z);

// The same for a caller that owns the window and asks for many positions. It
// remembers the boxes of cells that lie in one biome and the sites it needed.
class ZoomedBiomes {
public:
    ZoomedBiomes(contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t hashed_seed, std::vector<std::uint8_t> window);
    [[nodiscard]] std::uint8_t at(int x, int y, int z) {
        const auto box = boxes_[static_cast<std::size_t>(((y - shape_.min_y + 2) / 4 * 5 + (z + 2) / 4) * 5 + (x + 2) / 4)];
        return box >= 0 ? static_cast<std::uint8_t>(box) : zoom(x + 2, y - shape_.min_y + 2, z + 2);
    }

private:
    contracts::ChunkPos pos_;
    contracts::WorldShape shape_;
    std::int64_t seed_;
    std::vector<std::uint8_t> window_;
    std::vector<std::int16_t> boxes_; // the biome of all eight sites, or -1
    std::vector<std::optional<gameplay::biome_zoom::Site>> sites_;
    [[nodiscard]] std::uint8_t zoom(int x, int y, int z);
};

// Sample only one altitude per horizontal cell. Heights are offsets
// from min_y, in Z,X order. The input window is the same as above.
[[nodiscard]] std::array<std::uint8_t, 256> height_biomes(
    contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t hashed_seed,
    std::span<const std::uint8_t> window, std::span<const std::uint16_t, 256> heights);

} // namespace circuit::server
