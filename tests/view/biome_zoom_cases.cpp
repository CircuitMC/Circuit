// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/biome_zoom.hpp"
#include <circuit/gameplay/biome_zoom.hpp>
#include "../support/check.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace circuit;
using server::block_biomes;
using server::hashed_world_seed;
using test::require;

CIRCUIT_TEST("biome sampling uses the same signed digest as login and respawn") {
    require(hashed_world_seed(0) == 8794265229978523055LL &&
            hashed_world_seed(81985529216486895ULL) == -2535419513661138008LL &&
            hashed_world_seed(UINT64_C(1) << 63) == 6374347445474471398LL,
            "the world seed and the first eight hash bytes are little endian");
}

CIRCUIT_TEST("biome blocks retain their vertical extent and never query outside the supplied window") {
    std::array<std::uint8_t, 72> sites{};
    std::fill_n(sites.begin(), 36, 1);
    std::fill_n(sites.begin() + 36, 36, 2);
    const auto a = block_biomes({-1, 0}, {-64, 8}, hashed_world_seed(0), sites);
    const auto b = block_biomes({-1, 0}, {-64, 8}, hashed_world_seed(1), sites);
    require(a != b && a.size() == 2048, "the seed affects a vertical boundary");
    for (int i = 0; i < 256; ++i)
        require(a[i] == 1 && b[i] == 1 && a[1792 + i] == 2 && b[1792 + i] == 2, "outer labels are clamped");
    require(block_biomes({-1, 0}, {-64, 8}, hashed_world_seed(0), sites) == a, "no shared mutable cursor");
    for (contracts::WorldShape s : {contracts::WorldShape{-64, 12}, {-65, 8}, {-64, 7}, {-64, -8}}) {
        bool rejected{};
        try { (void)block_biomes({0, 0}, s, 0, sites); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "reject mismatched lattice shapes before evaluation");
    }
    bool outside{};
    try { (void)block_biomes({0, INT32_MAX}, {-64, 8}, 0, sites); } catch (const std::out_of_range&) { outside = true; }
    require(outside, "reject invalid coordinates before multiplication");
}

// Both releases, custom checkerboard of 11 colours at scale 30. Read the
// row of concrete blocks at each height from the stopped worlds. These
// labels describe the actual blocks, not the four-block biome palette.
CIRCUIT_TEST("block biome decisions reproduce observed material rows on both sides of region seams") {
    struct Row {
        contracts::ChunkPos pos;
        int y;
        int local_z;
        std::string_view colours;
    };
    constexpr Row rows[]{
        {{-1, -1}, -64, 13, "4666677777889999"},
        {{-1, -1}, -47, 15, "5666677788899990"},
        {{0, 0}, -64, 0, "0000000000112222"},
        {{0, 0}, -63, 0, "0000011111112222"},
        {{256, -1}, -64, 15, "0000111111223344"},
        {{-515, 457}, -63, 4, "99aaa00001111134"}
    };
    for (const auto& [pos, y, z, expected] : rows) {
        std::vector<std::uint8_t> window(96 * 36);
        for (int i = 0; i < static_cast<int>(window.size()); ++i) {
            const int diagonal = 4 * (pos.x + pos.z) + i % 6 + (i / 6) % 6 - 2;
            window[i] = static_cast<std::uint8_t>((diagonal % 11 + 11) % 11);
        }
        const auto cells = block_biomes(pos, {-64, 384}, -2535419513661138008LL, window);
        for (int x = 0; x < 16; ++x) {
            auto slot = cells[(y + 64) * 256 + z * 16 + x];
            require(slot < 11 && "0123456789a"[slot] == expected[x], "the block chose a different biome");
        }
    }
}

CIRCUIT_TEST("woodland height sampling agrees with full biome volumes across every quart edge") {
    for (auto pos : {contracts::ChunkPos{-1,0}, contracts::ChunkPos{0,-1}, contracts::ChunkPos{3219,-7045}}) {
        for (auto seed : {hashed_world_seed(41), hashed_world_seed(UINT64_MAX)}) {
            constexpr contracts::WorldShape shape{-64, 384};
            std::vector<std::uint8_t> window(36 * 96);
            std::uint32_t state = 41;
            for (auto& b : window) {
                state = state * 1664525u + 1013904223u;
                b = static_cast<std::uint8_t>(state >> 24);
            }
            const auto full = block_biomes(pos, shape, seed, window);
            std::array<std::uint16_t, 256> heights{};
            for (int base : {0, 1, 15, 118, 127, 193, 298, 367, 383}) {
                for (int i = 0; i < 256; ++i) heights[i] = (base + 17 * i) % shape.height;
                const auto at = server::height_biomes(pos, shape, seed, window, heights);
                for (int i = 0; i < 256; ++i) {
                    require(at[i] == full[256 * heights[i] + i], "nearest site and vertical clamps");
                    require(server::block_biome(pos, shape, seed, window, i % 16, shape.min_y + heights[i], i / 16) == at[i],
                            "one placement uses the same zoomed biome as a full layer");
                }
            }
            heights.back() = 384;
            bool rejected = false;
            try { (void)server::height_biomes(pos, shape, seed, window, heights); }
            catch (const std::invalid_argument&) { rejected = true; }
            require(rejected, "reject a height above the last block");
            for (const auto& [x, y, z] : std::array<std::array<int, 3>, 6>{{
                    {-1, 0, 0}, {16, 0, 0}, {0, 0, -1}, {0, 0, 16}, {0, -65, 0}, {0, 320, 0}}}) {
                rejected = false;
                try { (void)server::block_biome(pos, shape, seed, window, x, y, z); }
                catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "reject a candidate outside the column");
            }
        }
    }
}

CIRCUIT_TEST("animal biome sampling crosses both sides of chunk and height boundaries") {
    using gameplay::biome_zoom::Quart;
    using gameplay::biome_zoom::sample;
    const auto hash = hashed_world_seed(0);
    // Paired snowy plains and desert fills in a frozen seed-zero world.
    // The eight neighboring quart cells can lie on either side of a fill.
    require(sample(hash, {-4, -60, -7}) == Quart{-2, -15, -2} &&
            sample(hash, {-5, -60, 0}) == Quart{-1, -15, -1} &&
            sample(hash, {-7, -60, 6}) == Quart{-2, -16, 1} &&
            sample(hash, {5, -61, -6}) == Quart{1, -15, -2} &&
            sample(hash, {0, -60, -4}) == Quart{-1, -15, -2} &&
            sample(hash, {0, -60, -2}) == Quart{-1, -16, 0},
            "world-space coordinates and negative-cell rounding");
    for (auto seed : {hash, hashed_world_seed(UINT64_MAX)}) {
        constexpr contracts::ChunkPos column{-1, 0};
        constexpr contracts::WorldShape shape{-64, 20};
        std::array<std::uint8_t, 36 * 5> slots{};
        for (unsigned i = 0; i < slots.size(); ++i) slots[i] = static_cast<std::uint8_t>(i);
        const auto full = block_biomes(column, shape, seed, slots);
        for (int i = 0; i < 256 * shape.height; ++i) {
            const auto q = sample(seed, {column.x * 16 + (i & 15), shape.min_y + i / 256,
                                         column.z * 16 + ((i >> 4) & 15)});
            const int x = q.x - column.x * 4 + 1, z = q.z - column.z * 4 + 1;
            const int y = std::clamp(q.y - shape.min_y / 4, 0, shape.height / 4 - 1);
            require(x >= 0 && x < 6 && z >= 0 && z < 6 && full[i] == y * 36 + z * 6 + x,
                    "one site agrees with the full biome volume");
        }
    }
}

CIRCUIT_TEST("single biome queries agree with the whole column on and off region seams") {
    constexpr contracts::WorldShape shape{-64, 16};
    std::vector<std::uint8_t> window(4 * 36);
    for (std::size_t i = 0; i < window.size(); ++i) window[i] = static_cast<std::uint8_t>(i % 6 > 2 && i / 36 != 2 ? 1 + i / 6 % 3 : 0);
    const auto seed = hashed_world_seed(5);
    const auto whole = block_biomes({-3, 7}, shape, seed, window);
    const server::ZoomedBiomes single({-3, 7}, shape, seed, window);
    for (int i = 0; i < static_cast<int>(whole.size()); ++i)
        require(single.at(i % 16, shape.min_y + i / 256, i / 16 % 16) == whole[static_cast<std::size_t>(i)], "the same nearest site");
}
} // namespace
