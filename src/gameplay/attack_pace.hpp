// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <cstdint>

namespace circuit::gameplay::detail {

// Ticks from one melee hit to the next on a player who stands still, from
// both official servers on three difficulties. Every repetition of a kind
// had the same distance; the warden keeps its own clock.
[[nodiscard]] constexpr std::uint8_t attack_interval(EntityKind kind, bool young = false) noexcept {
    switch (kind) {
    case EntityKind::hoglin: case EntityKind::zoglin: return young ? 16 : 41;
    case EntityKind::piglin: case EntityKind::piglin_brute: return 21;
    case EntityKind::ravager: return 29;
    default: return 20;
    }
}

} // namespace circuit::gameplay::detail
