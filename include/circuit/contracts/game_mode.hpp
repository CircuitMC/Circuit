// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace circuit {

// Adventure changes block permissions without granting creative abilities.
[[nodiscard]] constexpr bool survival_like(std::uint8_t mode) noexcept {
    return mode == 0 || mode == 2;
}

[[nodiscard]] constexpr bool valid_player_mode(std::uint8_t mode, bool adventure) noexcept {
    return mode == 0 || mode == 1 || mode == 3 || (mode == 2 && adventure);
}

} // namespace circuit
