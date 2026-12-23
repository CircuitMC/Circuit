// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/level_random.hpp>
#include <array>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <utility>

namespace circuit::gameplay {

class Simplex2D {
public:
    // The seed and stream position are selected by the caller. Reserve
    // three double draws before shuffling the gradient table.
    explicit constexpr Simplex2D(LevelRandom random) noexcept : Simplex2D(draw(random)) {}

    // Consecutive octaves consume one stream, including bounded-draw retries.
    static constexpr Simplex2D draw(LevelRandom& random) noexcept {
        Simplex2D result;
        auto& order = result.order_;
        for (int i = 0; i < 3; ++i) (void)random.next_double();
        std::iota(order.begin(), order.end(), 0);
        for (int i = 0; i < 256; ++i) std::swap(order[i], order[i + random.next_int(256 - i)]);
        return result;
    }

    [[nodiscard]] double sample(double px, double pz) const noexcept {
        // Two-dimensional simplex noise. Skew into a square grid to locate
        // the triangle, then evaluate the compact kernels in the original plane.
        constexpr double skew = 0.3660254037844386;
        constexpr double unskew = 0.21132486540518713;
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
            const auto hash = [this](int n) { return order_[static_cast<std::uint8_t>(n)]; };
            const auto direction = hash(i + a + hash(j + b)) % 12;
            const auto along = direction < 8 ? u : v;
            const auto across = direction < 4 ? v : 0.;
            const auto dot = ((direction & 1) ? -along : along) + ((direction & 2) ? -across : across);
            const auto w2 = weight * weight;
            return w2 * w2 * dot;
        };
        const auto middle = dx > dz ? corner(1, 0) : corner(0, 1);
        return 70. * (corner(0, 0) + middle + corner(1, 1));
    }

private:
    constexpr Simplex2D() noexcept = default;
    std::array<std::uint8_t, 256> order_{};
};

} // namespace circuit::gameplay
