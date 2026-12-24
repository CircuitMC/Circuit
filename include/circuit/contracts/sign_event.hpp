// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace circuit::contracts::sign_event {
enum class Action : std::uint8_t { place, dye, glow, clear, wax, denied };

constexpr std::uint64_t payload(std::uint32_t state, std::uint32_t operation) noexcept {
    return state | (std::uint64_t{operation} << 32);
}
constexpr std::uint64_t payload(std::uint32_t state, Action action) noexcept {
    return payload(state, static_cast<std::uint32_t>(action));
}
constexpr bool valid_action(std::uint64_t a) noexcept {
    return (a >> 32) <= static_cast<std::uint32_t>(Action::denied);
}
} // namespace circuit::contracts::sign_event
