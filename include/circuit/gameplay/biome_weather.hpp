// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/temperature.hpp>

namespace circuit::gameplay {

// Per-world climate can differ from the defaults for the same registry
// key. A missing entry uses the release defaults, including on old saves.
struct BiomeWeather {
    float temperature{};
    bool precipitation{}, frozen{};

    [[nodiscard]] float base(int x, int z) const noexcept {
        return frozen && temperature::ocean_patch(x, z) ? .2f : temperature;
    }
    [[nodiscard]] bool cold(int x, int y, int z, int sea) const noexcept {
        return temperature::cold(base(x, z), sea, y, y <= sea + 17 ? 0.f : temperature::offset(x, z));
    }
    bool operator==(const BiomeWeather&) const = default;
};

} // namespace circuit::gameplay
