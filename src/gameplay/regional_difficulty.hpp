// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/population_traits.hpp>
#include <algorithm>
#include <cstdint>

namespace circuit::gameplay::detail {

// Java regional difficulty uses total daytime, including changes by
// commands, independently of the cumulative age of the attacker's column.
// The time factor grows from day 3 through day 63. See the Difficulty
// reference in SERVER.md for the other bounds.
[[nodiscard]] constexpr float regional_difficulty(std::uint8_t setting, std::int64_t day_time,
                                                  std::int64_t inhabited) noexcept {
    if (!setting) return 0.f;
    const float time = std::clamp((static_cast<float>(day_time) - 72000.f) / 1440000.f, 0.f, 1.f) * .25f;
    const float moon = std::min(moon_brightness(day_time) * .25f, time);
    const float occupied = std::clamp(static_cast<float>(inhabited) / 3600000.f, 0.f, 1.f);
    const float local = occupied * (setting == 3 ? 1.f : .75f) + moon;
    return setting * (.75f + time + local * (setting == 1 ? .5f : 1.f));
}

} // namespace circuit::gameplay::detail
