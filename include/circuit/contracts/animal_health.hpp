// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>

namespace circuit::contracts {

// In animal damage traces an integer health value keeps its historic
// encoding. Only a nonintegral value carries the exact binary32 bits.
// This field is not the packed pair in animal_strike.
[[nodiscard]] inline std::optional<float> read_animal_health(std::uint64_t bits) noexcept {
    if (bits <= 10) return static_cast<float>(bits);
    if (bits >> 32 != 1) return std::nullopt;
    const float hp = std::bit_cast<float>(static_cast<std::uint32_t>(bits));
    if (!(hp > 0 && hp < 10) || hp == std::floor(hp)) return std::nullopt;
    return hp;
}

[[nodiscard]] inline std::uint64_t encode_animal_health(float hp) noexcept {
    if (!(hp >= 0 && hp <= 10) || std::signbit(hp)) return UINT64_MAX;
    if (hp == std::floor(hp)) return static_cast<std::uint64_t>(hp);
    return (std::uint64_t{1} << 32) | std::bit_cast<std::uint32_t>(hp);
}

} // namespace circuit::contracts
