// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/simplex.hpp>

namespace circuit::gameplay::temperature {

// The offset belongs to the column, independent of the world seed. The
// lattice parameters were fitted to first-cold-block observations on dry
// profiles. This stream is private and never consumes simulation draws.
inline float offset(int x, int z) noexcept {
    static constexpr Simplex2D noise{LevelRandom(1234)};
    return static_cast<float>(8. * noise.sample(x * .125, z * .125));
}

// Both frozen oceans have matching patches with a replacement base
// temperature. The modifier is independent of height and world seed.
inline bool ocean_patch(int x, int z) noexcept {
    static constexpr auto bands = [] {
        LevelRandom stream(3456);
        return std::array{Simplex2D::draw(stream), Simplex2D::draw(stream), Simplex2D::draw(stream)};
    }();
    static constexpr Simplex2D detail{LevelRandom(2345)};
    const double u = .05 * x, v = .05 * z;
    const double region = bands[0].sample(u, v) + 2. * bands[1].sample(u * .5, v * .5) +
                          4. * bands[2].sample(u * .25, v * .25);
    return region + detail.sample(.2 * x, .2 * z) < .3 && detail.sample(.09 * x, .09 * z) < .8;
}

inline bool cold(float base, int sea, int y, float noise) noexcept {
    const auto edge = sea + 17;
    if (y <= edge) return base < .15f;
    const auto rise = static_cast<float>(y) + noise - static_cast<float>(edge);
    return base - rise * .05f / 40.f < .15f;
}

} // namespace circuit::gameplay::temperature
