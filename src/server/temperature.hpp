// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/level_random.hpp>
#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <utility>

namespace circuit::server::temperature {

// The offset belongs to the column, independent of the world seed. The
// lattice parameters were fitted to first-cold-block observations on dry
// profiles. This stream is private and never consumes simulation draws.
inline float offset(int x, int z) noexcept {
    static constexpr auto permutation = [] {
        gameplay::LevelRandom random(1234);
        for (int i = 0; i < 3; ++i) (void)random.next_double();
        std::array<std::uint8_t, 256> order{};
        std::iota(order.begin(), order.end(), 0);
        for (int i = 0; i < 256; ++i) std::swap(order[i], order[i + random.next_int(256 - i)]);
        return order;
    }();
    // Two-dimensional simplex noise. Skew into a square grid to locate
    // the triangle, then evaluate the compact kernels in the original plane.
    constexpr double skew = 0.3660254037844386;
    constexpr double unskew = 0.21132486540518713;
    const auto px = x * .125, pz = z * .125;
    const auto shift = (px + pz) * skew;
    const auto i = static_cast<int>(std::floor(px + shift));
    const auto j = static_cast<int>(std::floor(pz + shift));
    const auto back = (i + j) * unskew;
    const auto dx = px - (i - back), dz = pz - (j - back);
    const auto corner = [&](int a, int b) {
        const auto u = dx - a + (a + b) * unskew;
        const auto v = dz - b + (a + b) * unskew;
        const auto weight = .5 - u * u - v * v;
        if (weight <= 0.) return 0.;
        const auto hash = [](int n) { return permutation[static_cast<std::uint8_t>(n)]; };
        const auto direction = hash(i + a + hash(j + b)) % 12;
        const auto along = direction < 8 ? u : v;
        const auto across = direction < 4 ? v : 0.;
        const auto dot = ((direction & 1) ? -along : along) + ((direction & 2) ? -across : across);
        const auto w2 = weight * weight;
        return w2 * w2 * dot;
    };
    const auto middle = dx > dz ? corner(1, 0) : corner(0, 1);
    return static_cast<float>(8. * 70. * (corner(0, 0) + middle + corner(1, 1)));
}

inline bool cold(float base, int sea, int y, float noise) noexcept {
    const auto edge = sea + 17;
    if (y <= edge) return base < .15f;
    const auto rise = static_cast<float>(y) + noise - static_cast<float>(edge);
    return base - rise * .05f / 40.f < .15f;
}

} // namespace circuit::server::temperature
