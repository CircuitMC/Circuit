// SPDX-License-Identifier: AGPL-3.0-only
#include "biome_zoom.hpp"
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <stdexcept>

namespace circuit::server {
std::int64_t hashed_world_seed(std::uint64_t seed) {
    // Both the hash input and the truncated digest use little-endian order.
    std::array<unsigned char, 8> input{};
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = static_cast<unsigned char>(seed >> (8 * i));
    std::array<unsigned char, 32> digest{};
    unsigned int length = 0;
    if (EVP_Digest(input.data(), input.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 ||
        length != digest.size()) throw std::runtime_error("cannot hash the world seed");
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < input.size(); ++i)
        value |= std::uint64_t{digest[i]} << (8 * i);
    return std::bit_cast<std::int64_t>(value);
}

namespace {
// Arithmetic on the unsigned ring also covers negative cell coordinates.
// Each site owns a jittered centre. It never consumes a world random draw.
constexpr std::uint64_t mix(std::uint64_t state, std::uint64_t value) {
    return state * (state * 6364136223846793005ULL + 1442695040888963407ULL) + value;
}

double jitter(std::uint64_t state) {
    return (static_cast<double>((state >> 24) & 1023) / 1024. - .5) * .9;
}

struct Site {
    double x, y, z;
    std::uint8_t slot;
};

Site site(std::uint64_t seed, int x, int y, int z, std::uint8_t slot) {
    const auto round = [&](std::uint64_t s) { return mix(mix(mix(s, x), y), z); };
    const auto sx = round(round(seed));
    const auto sy = mix(sx, seed);
    return {jitter(sx), jitter(sy), jitter(mix(sy, seed)), slot};
}

constexpr int row = 6, plane = row * row;

// Candidate order is X, then Y, then Z. Exact ties keep the first site.
std::uint8_t nearest(const auto& sample, double x, double y, double z) {
    double best = std::numeric_limits<double>::infinity();
    std::uint8_t winner{};
    for (int i = 0; i < 8; ++i) {
        const int dx = i >> 2, dy = (i >> 1) & 1, dz = i & 1;
        const auto& p = sample(dx, dy, dz);
        const double a = x - dx + p.x, b = y - dy + p.y, c = z - dz + p.z;
        const auto distance = c * c + b * b + a * a;
        if (distance < best) {
            best = distance;
            winner = p.slot;
        }
    }
    return winner;
}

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
} // namespace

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
        const int gx = x / 4, gy = (y + 2) / 4 - 1, gz = z / 4;
        const auto sample = [&](int dx, int dy, int dz) {
            const auto row_at = std::clamp(gy + dy, 0, layers - 1) * plane + (gz + dz) * row;
            return site(seed, pos.x * 4 + gx + dx - 1, shape.min_y / 4 + gy + dy,
                        pos.z * 4 + gz + dz - 1, window[row_at + gx + dx]);
        };
        result[i] = nearest(sample, (x % 4) * .25, ((y + 2) % 4) * .25, (z % 4) * .25);
    }
    return result;
}
} // namespace circuit::server
