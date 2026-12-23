// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <array>
#include <bit>
#include <cstdint>
#include <utility>

namespace circuit::gameplay::end_spike {

struct Pillar {
    contracts::BlockPos pedestal;
    int radius;
    bool guarded;
};

// The ring has fixed centers, including the negative-Z rounding at
// its western end. Only the assignment of sizes to centers is shuffled.
// The shuffle uses its own legacy stream, not the feature's yaw stream.
inline std::array<Pillar, 10> ring(std::uint64_t seed) {
    constexpr std::array<contracts::BlockPos, 10> centers{{
        {42, 0, 0}, {33, 0, 24}, {12, 0, 39}, {-13, 0, 39}, {-34, 0, 24},
        {-42, 0, -1}, {-34, 0, -25}, {-13, 0, -40}, {12, 0, -40}, {33, 0, -25}
    }};
    LevelRandom source(std::bit_cast<std::int64_t>(seed));
    LevelRandom order(source.next_long() & 65535);
    std::array sizes{0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    for (int n = 10; n > 1; --n) std::swap(sizes[n - 1], sizes[order.next_int(n)]);
    std::array<Pillar, 10> pillars{};
    for (int i = 0; i < 10; ++i) {
        const int size = sizes[i];
        auto pos = centers[i];
        pos.y = 76 + 3 * size;
        pillars[i] = {pos, 2 + size / 3, size == 1 || size == 2};
    }
    return pillars;
}

// Each cage is a 5 by 5 roof and three hollow rings. Side connections
// point at other bars in the same layer only.
constexpr bool cage(int x, int y, int z) noexcept {
    return x >= -2 && x <= 2 && z >= -2 && z <= 2 && y >= 0 && y <= 3 &&
           (y == 3 || x == -2 || x == 2 || z == -2 || z == 2);
}

} // namespace circuit::gameplay::end_spike
