// SPDX-License-Identifier: AGPL-3.0-only
#include "biome_zoom.hpp"
#include <circuit/gameplay/biome_zoom.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace circuit::server {
namespace {
using gameplay::biome_zoom::Site;
using gameplay::biome_zoom::nearest;
using gameplay::biome_zoom::site;

constexpr int row = 6, plane = row * row;

bool uniform(const Site* p) {
    for (int i : {1, row, row + 1, plane, plane + 1, plane + row, plane + row + 1})
        if (p[i].slot != p->slot) return false;
    return true;
}

int check_window(contracts::ChunkPos pos, contracts::WorldShape shape, std::span<const std::uint8_t> window) {
    constexpr int edge = contracts::world_border / 16;
    if (pos.x < -edge || pos.x >= edge || pos.z < -edge || pos.z >= edge)
        throw std::out_of_range("biome column outside the world");
    if (shape.height < 4 || shape.height > 4096 || shape.height % 4 || shape.min_y % 4 ||
        window.size() != static_cast<std::size_t>(shape.height / 4 * plane))
        throw std::invalid_argument("invalid biome window");
    return shape.height / 4;
}

std::uint8_t zoom(contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t seed,
                  std::span<const std::uint8_t> window, int layers, int x, int y, int z) {
    const int gx = x / 4, gy = (y + 2) / 4 - 1, gz = z / 4;
    const auto sample = [&](int dx, int dy, int dz) {
        const auto row_at = std::clamp(gy + dy, 0, layers - 1) * plane + (gz + dz) * row;
        return site(seed, pos.x * 4 + gx + dx - 1, shape.min_y / 4 + gy + dy,
                    pos.z * 4 + gz + dz - 1, window[row_at + gx + dx]);
    };
    return nearest(sample, (x % 4) * .25, ((y + 2) % 4) * .25, (z % 4) * .25);
}
} // namespace

std::uint8_t block_biome(contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t seed,
                         std::span<const std::uint8_t> window, int x, int y, int z) {
    const auto layers = check_window(pos, shape, window);
    if (x < 0 || x >= 16 || z < 0 || z >= 16 || !shape.contains_y(y))
        throw std::invalid_argument("position outside biome window");
    return zoom(pos, shape, seed, window, layers, x + 2, y - shape.min_y, z + 2);
}

ZoomedBiomes::ZoomedBiomes(contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t hashed_seed,
                           std::vector<std::uint8_t> window)
    : pos_(pos), shape_(shape), seed_(hashed_seed), window_(std::move(window)) {
    const int layers = check_window(pos, shape, window_);
    boxes_.reserve(static_cast<std::size_t>((layers + 1) * 25));
    sites_.resize(static_cast<std::size_t>((layers + 2) * plane));
    for (int y = 0; y <= layers; ++y) {
        const auto* low = window_.data() + std::max(y - 1, 0) * plane;
        const auto* high = window_.data() + std::min(y, layers - 1) * plane;
        for (int z = 0; z < 5; ++z) for (int x = 0; x < 5; ++x) {
            const int at = z * row + x;
            const auto slot = low[at];
            const bool same = std::ranges::all_of(std::array{low + at, high + at}, [slot](const auto* p) {
                return p[0] == slot && p[1] == slot && p[row] == slot && p[row + 1] == slot;
            });
            boxes_.push_back(same ? slot : std::int16_t{-1});
        }
    }
}

std::uint8_t ZoomedBiomes::zoom(int x, int y, int z) {
    const int layers = shape_.height / 4;
    const auto sample = [&](int dx, int dy, int dz) -> const Site& {
        const int gx = x / 4 + dx, gy = y / 4 + dy, gz = z / 4 + dz;
        auto& known = sites_[static_cast<std::size_t>((gy * row + gz) * row + gx)];
        if (!known) known = site(static_cast<std::uint64_t>(seed_), pos_.x * 4 + gx - 1, shape_.min_y / 4 + gy - 1, pos_.z * 4 + gz - 1,
                                 window_[static_cast<std::size_t>((std::clamp(gy - 1, 0, layers - 1) * row + gz) * row + gx)]);
        return *known;
    };
    return nearest(sample, (x % 4) * .25, (y % 4) * .25, (z % 4) * .25);
}

std::vector<std::uint8_t> block_biomes(contracts::ChunkPos pos, contracts::WorldShape shape,
                                       std::int64_t hashed_seed, std::span<const std::uint8_t> window) {
    const auto layers = check_window(pos, shape, window);
    std::vector<Site> sites;
    sites.reserve((layers + 2) * plane);
    // Outside the vertical range the *label* is clamped, but the site
    // still has its own absolute coordinates and its own jitter.
    for (int y = -1; y <= layers; ++y) {
        const auto start = plane * std::clamp(y, 0, layers - 1);
        for (int z = 0; z < row; ++z) for (int x = 0; x < row; ++x)
            sites.push_back(site(hashed_seed, pos.x * 4 + x - 1, shape.min_y / 4 + y,
                                 pos.z * 4 + z - 1, window[start + row * z + x]));
    }

    std::vector<std::uint8_t> result(shape.height * 256);
    // Each box of up to 64 blocks sees exactly the same eight sites.
    // Only boxes on a biome boundary need the distance calculation.
    for (int gy = 0; gy <= layers; ++gy) for (int gz = 0; gz <= 4; ++gz) for (int gx = 0; gx <= 4; ++gx) {
        const auto* box = sites.data() + gy * plane + gz * row + gx;
        const bool same = uniform(box);
        const auto sample = [box](int dx, int dy, int dz) -> const Site& {
            return box[dx + dy * plane + dz * row];
        };
        const int ox = 4 * gx - 2, oy = 4 * gy - 2, oz = 4 * gz - 2;
        const int first = std::max(ox, 0), stop = std::min(16, ox + 4);
        for (int y = std::max(oy, 0); y < std::min(shape.height, oy + 4); ++y) {
            for (int z = std::max(oz, 0); z < std::min(16, oz + 4); ++z) {
                auto* out = result.data() + 256 * y + 16 * z;
                if (same) std::fill(out + first, out + stop, box->slot);
                else for (int x = first; x < stop; ++x)
                    out[x] = nearest(sample, (x - ox) * .25, (y - oy) * .25, (z - oz) * .25);
            }
        }
    }
    return result;
}


std::array<std::uint8_t, 256> height_biomes(
    contracts::ChunkPos pos, contracts::WorldShape shape, std::int64_t seed,
    std::span<const std::uint8_t> window, std::span<const std::uint16_t, 256> heights) {
    const auto layers = check_window(pos, shape, window);
    std::array<std::uint8_t, 256> result{};
    for (int i = 0; i < 256; ++i) {
        const int y = heights[i];
        if (y >= shape.height) throw std::invalid_argument("height outside biome window");
        const int x = (i & 15) + 2, z = (i >> 4) + 2;
        result[i] = zoom(pos, shape, seed, window, layers, x, y, z);
    }
    return result;
}
} // namespace circuit::server
