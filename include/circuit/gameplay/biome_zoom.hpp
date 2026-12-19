// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstdint>
#include <limits>

namespace circuit::gameplay::biome_zoom {
// Arithmetic on the unsigned ring also covers negative cell coordinates.
// Each site owns a jittered centre. It never consumes a world random draw.
constexpr std::uint64_t mix(std::uint64_t state, std::uint64_t value) {
    return state * (state * 6364136223846793005ULL + 1442695040888963407ULL) + value;
}

inline double jitter(std::uint64_t state) {
    return (static_cast<double>((state >> 24) & 1023) / 1024. - .5) * .9;
}

struct Site {
    double x, y, z;
    std::uint8_t slot;
};

inline Site site(std::uint64_t seed, int x, int y, int z, std::uint8_t slot) {
    const auto round = [&](std::uint64_t s) { return mix(mix(mix(s, x), y), z); };
    const auto sx = round(round(seed));
    const auto sy = mix(sx, seed);
    return {jitter(sx), jitter(sy), jitter(mix(sy, seed)), slot};
}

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

// The returned coordinates are absolute quart cells. Clamp only the
// selected label to world height, never a candidate's geometric center.
struct Quart {
    int x{}, y{}, z{};
    bool operator==(const Quart&) const = default;
};

inline Quart sample(std::int64_t hash, contracts::BlockPos block) {
    const auto lower = [](int n) { return static_cast<int>((std::int64_t{n} - 2) >> 2); };
    const auto offset = [](int n) { return ((static_cast<unsigned>(n) - 2) & 3U) * .25; };
    const Quart at{lower(block.x), lower(block.y), lower(block.z)};
    const auto corner = [=](int x, int y, int z) {
        const auto slot = static_cast<std::uint8_t>(x * 4 + y * 2 + z);
        return site(hash, at.x + x, at.y + y, at.z + z, slot);
    };
    const auto winner = nearest(corner, offset(block.x), offset(block.y), offset(block.z));
    return {at.x + (winner >> 2), at.y + ((winner >> 1) & 1), at.z + (winner & 1)};
}
} // namespace circuit::gameplay::biome_zoom
