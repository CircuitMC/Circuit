// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <cmath>
#include <optional>

namespace circuit::gameplay::detail::mace {
struct Target {
    contracts::Vec3 position;
    bool grounded;
    EntityId mob{};
    contracts::PlayerKey player{};
};

inline constexpr double radius = 3.5;

// The vertical component is fixed. Horizontal reach is measured along
// the full direction, so a target above the impact moves less sideways.
[[nodiscard]] inline std::optional<contracts::Vec3> impulse(contracts::Vec3 at, contracts::Vec3 pos,
                                                            double resistance, bool heavy) {
    const auto x = pos.x - at.x, y = pos.y - at.y, z = pos.z - at.z;
    const double d = std::sqrt(x*x + y*y + z*z);
    if (d >= radius || resistance >= 1.) return {};
    const double strength = (radius - d) * .7f * (heavy ? 2. : 1.) * (1. - resistance);
    const double scale = d < 1.e-4 ? 0. : strength / d;
    return contracts::Vec3{x * scale, .7f, z * scale};
}

void land(RuleContext&, PlayerInventory&, Target, float fall, float wind_radius, float wind_strength);
} // namespace circuit::gameplay::detail::mace
