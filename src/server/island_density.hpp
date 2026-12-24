// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/simplex.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace circuit::server {

// An island field is constant along Y. On the eight-block grid the
// observed height profiles are an upper envelope of cones. Island
// centres lie on every other grid point beyond the central exclusion.
class IslandDensity {
    gameplay::Simplex2D sites_;

    static gameplay::LevelRandom stream(std::int64_t seed) noexcept {
        gameplay::LevelRandom stream(seed);
        for (int i = 0; i < 17292; ++i) (void)stream.next_int();
        return stream;
    }

public:
    // One evaluation covers at most 48 blocks plus the far edge of
    // its halo. No two grid sites in it can alias modulo eight. This
    // scratch belongs to the caller, never to the shared world field.
    class Window {
        std::array<double, 64> values_;
        std::uint64_t filled_{};

    public:
        double sample(const IslandDensity& field, int x, int z) noexcept {
            const auto i = static_cast<unsigned>(((z / 8) & 7) * 8 + ((x / 8) & 7));
            const auto bit = std::uint64_t{1} << i;
            if (!(filled_ & bit)) {
                values_[i] = field.sample(x, z);
                filled_ |= bit;
            }
            return values_[i];
        }
    };

    explicit IslandDensity(std::int64_t seed) noexcept : sites_(stream(seed)) {}

    [[nodiscard]] double sample(int x, int z) const noexcept {
        // Truncation at zero is observable on both negative axes.
        const int u = x / 8, v = z / 8;
        // The ramp resets at 65,536 grid steps. Between 46,341 and
        // 65,535 it stays empty even above the normal lower bound.
        // Compute the observed 32-bit wrap without signed overflow.
        const auto square = [](int t) {
            const auto n = static_cast<std::uint32_t>(t);
            return n * n;
        };
        const auto radius = square(u) + square(v);
        if (radius >= 0x80000000U) return std::numeric_limits<double>::quiet_NaN();
        float height = radius >= 625 ? -100.f : 100.f - 8.f * std::sqrt(static_cast<float>(radius));
        if (std::abs(u) >= 100 || std::abs(v) >= 100 || radius >= 100 * 100) {
            // Even the widest cone reaches the lower clamp within 23
            // grid steps. Test distance before sampling the site noise.
            for (int a = u / 2 - 11; a <= u / 2 + 11; ++a) {
                const int dx = u - 2 * a;
                for (int b = v / 2 - 11; b <= v / 2 + 11; ++b) {
                    const int dz = v - 2 * b;
                    const int d = dx * dx + dz * dz;
                    if (d > 493 || static_cast<std::int64_t>(a) * a + static_cast<std::int64_t>(b) * b <= 4096) continue;
                    // Nearby profiles only constrain these weights modulo
                    // 13. Distant profiles resolve the rounding of each
                    // term and then of the sum before taking the residue.
                    const float east = static_cast<float>(3439LL * std::abs(a));
                    const float south = static_cast<float>(147LL * std::abs(b));
                    const int slope = 9 + static_cast<int>(static_cast<std::uint64_t>(east + south) % 13);
                    const auto top = 100.f - static_cast<float>(slope) * std::sqrt(static_cast<float>(d));
                    if (top > height && sites_.sample(a, b) < -.9) height = top;
                }
            }
        }
        return (std::min(height, 80.f) - 8.) / 128.;
    }
};

} // namespace circuit::server
