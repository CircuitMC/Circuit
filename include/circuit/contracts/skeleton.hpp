// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace circuit::contracts {

// The first three species fit the legacy two-bit fields. Wither
// skeletons require the separate command and damage records.
enum class SkeletonSpecies : std::uint8_t { none, skeleton, stray, bogged, wither_skeleton };

[[nodiscard]] constexpr bool skeleton_species_valid(SkeletonSpecies kind) noexcept {
    return kind >= SkeletonSpecies::skeleton && kind <= SkeletonSpecies::bogged;
}

[[nodiscard]] constexpr float skeleton_max_health(SkeletonSpecies kind) noexcept {
    return kind == SkeletonSpecies::bogged ? 16.f : 20.f;
}

} // namespace circuit::contracts
