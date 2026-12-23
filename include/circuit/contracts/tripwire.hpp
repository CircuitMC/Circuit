// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <bit>
#include <utility>

namespace circuit::contracts::tripwire {

enum class Action : std::uint8_t { attach = 1, detach, power_on, power_off };

[[nodiscard]] constexpr float pitch(Action action, std::uint64_t bits) noexcept {
    if (action == Action::detach) {
        if (bits > UINT32_MAX) return 0;
        const auto value = std::bit_cast<float>(static_cast<std::uint32_t>(bits));
        return value >= 1.2f / 1.1f && value <= 1.2f / .9f ? value : 0;
    }
    if (bits) return 0;
    if (action == Action::attach) return .7f;
    if (action == Action::power_on) return .6f;
    if (action == Action::power_off) return .5f;
    return 0;
}

[[nodiscard]] constexpr bool valid(const TraceRecord& e) noexcept {
    return e.kind == TraceKind::tripwire_sound && !e.c && e.a <= std::to_underlying(Action::power_off) &&
           pitch(static_cast<Action>(e.a), e.b) > 0;
}

} // namespace circuit::contracts::tripwire
