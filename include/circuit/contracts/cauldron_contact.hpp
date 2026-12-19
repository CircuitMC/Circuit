// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>

namespace circuit::contracts::cauldron_event {

enum class Action : std::uint8_t {
    player_lava = 1, player_extinguished = 2, item_destroyed = 3,
    neutral_extinguished = 4, hostile_extinguished = 5, creature_ignited = 6
};

// The subject may have moved or been removed by publication time.
// Retain the sound origin in 1/16384 blocks. Truncate before subtracting
// the cell origin to preserve the signed eighths on the wire.
[[nodiscard]] inline std::uint64_t payload(Action action, Vec3 origin) noexcept {
    if (!within_border(origin) || origin.y < -4096 || origin.y > 4098 ||
        action < Action::player_lava || action > Action::creature_ignited) return 0;
    const auto pos = block_of(origin);
    const auto part = [](double value, std::int32_t cell) {
        return static_cast<std::uint64_t>(static_cast<std::int64_t>(value * 16384) - std::int64_t{cell} * 16384);
    };
    return static_cast<std::uint8_t>(action) | (part(origin.x, pos.x) << 16) |
           (part(origin.y, pos.y) << 32) | (part(origin.z, pos.z) << 48);
}

[[nodiscard]] constexpr Action action(const TraceRecord& e) noexcept {
    return e.kind == TraceKind::cauldron_contact ? static_cast<Action>(e.c & 255) : Action{};
}

[[nodiscard]] constexpr Vec3 origin(const TraceRecord& e) noexcept {
    const auto part = [&](int shift) { return static_cast<std::uint16_t>(e.c >> shift) / 16384.; };
    return {e.pos.x + part(16), e.pos.y + part(32), e.pos.z + part(48)};
}

} // namespace circuit::contracts::cauldron_event
