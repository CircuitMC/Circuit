// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {
// Same argument order as atan2(dz, dx).
// A direction fitted to measured yaw and velocity on level approaches.
// Direct atan2 crosses an adjacent motion-table bin on some diagonals.
// Estimate inverse distance in binary exponent space and apply one
// Newton refinement. A correction of 0.0675 and a 1/256 grid fit the
// calibration headings. These are empirical, not exact engine constants.
// Projectile launch and flight angles use a finer fit. The final
// angular error includes the cubic term of asin near zero. Keep the
// walking approximation unchanged for recorded navigation histories.
template<bool projectile>
inline double measured_bearing(double dx, double dz) noexcept {
    const double squared = dx * dx + dz * dz;
    if (!std::isnormal(squared)) return std::atan2(dz, dx);
    int exponent{};
    const double mantissa = std::frexp(squared, &exponent);
    // Approximate log2(squared) by exponent + 2 * (mantissa - 1).
    // Invert that linear interpolation to obtain the initial estimate.
    const double power = 1 - mantissa - 0.5 * exponent - (projectile ? 0.06755 : 0.0675);
    const double whole = std::floor(power);
    const double estimate = std::ldexp(1 + (power - whole), static_cast<int>(whole));
    const double scale = estimate * (1.5 - 0.5 * squared * estimate * estimate);
    const double x = std::abs(dx) * scale, z = std::abs(dz) * scale;

    // Find the closest sine on the smaller axis and correct by the
    // signed angular residual against that unit direction.
    const auto [minor, major] = std::minmax(x, z);
    const double grid = std::round(minor * 256) / 256;
    const double offset = minor * std::sqrt(1 - grid * grid) - major * grid;
    double bearing = std::asin(grid) + offset;
    if constexpr (projectile) bearing += offset * offset * offset / 6;
    const double quadrant = x < z ? std::numbers::pi / 2 - bearing : bearing;
    return std::copysign(dx < 0 ? std::numbers::pi - quadrant : quadrant, dz);
}

inline double entity_bearing(double dx, double dz) noexcept {
    return measured_bearing<false>(dx, dz);
}

inline float arrow_angle(double dx, double dz) noexcept {
    return static_cast<float>(measured_bearing<true>(dx, dz) * 57.2957763671875);
}
} // namespace circuit::gameplay::detail
