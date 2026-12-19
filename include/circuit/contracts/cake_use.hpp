// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/trace.hpp>

namespace circuit::contracts {

enum class CakeUse : std::uint8_t { place_cake = 1, place_candle, add_candle, extinguish, bite };

struct CakeUseEvent {
    CakeUse action{};
    std::uint8_t slot{};

    [[nodiscard]] constexpr std::uint64_t payload() const noexcept {
        return static_cast<std::uint8_t>(action) | (std::uint64_t{slot} << 8);
    }
    bool operator==(const CakeUseEvent&) const = default;
};

[[nodiscard]] constexpr std::optional<CakeUseEvent> cake_use_data(const TraceRecord& event) noexcept {
    if (event.kind != TraceKind::cake_use || event.c >> 16) return {};
    const auto slot = static_cast<std::uint8_t>(event.c >> 8);
    const auto action = static_cast<CakeUse>(event.c & 255);
    if (slot < hotbar_first || slot > offhand_slot || action < CakeUse::place_cake || action > CakeUse::bite ||
        (action == CakeUse::bite && slot == offhand_slot)) return {};
    return CakeUseEvent{action, slot};
}

} // namespace circuit::contracts
