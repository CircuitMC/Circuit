// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace circuit::gameplay::detail {
// Item duration scaling precedes the distance calculation. On both
// versions a finite level must have at least 21 ticks after rounding.
inline std::int32_t splash_duration(std::int32_t ticks, double strength) noexcept {
    if (ticks == effects::infinite) return ticks;
    return static_cast<std::int32_t>(std::round(ticks * strength));
}

inline float splash_amount(std::uint8_t id, std::int32_t amplifier, double strength) noexcept {
    const double base = id == 5 ? 4.0 : 6.0;
    const double amount = std::round(std::ldexp(base * strength, amplifier));
    return static_cast<float>(std::min(amount, static_cast<double>(std::numeric_limits<float>::max())));
}

// The projectile position is the center of the splash. The caller
// decodes its stack once and computes strength for each recipient.
void splash_player(RuleContext&, contracts::PlayerKey target, const Entity& potion,
                   double strength, const GameData::SplashEffects&);

} // namespace circuit::gameplay::detail
