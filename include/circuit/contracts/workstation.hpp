// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>

namespace circuit::contracts {

enum class WorkstationUse : std::uint8_t {
    cut = 1, weave = 2, map = 3, smith = 4, grind = 5, forge = 6, break_anvil = 7, enchant = 8
};

struct WorkstationEvent {
    WorkstationUse action{};
    float pitch{1.f};

    // Only the enchanting sound has variable pitch. Keep its exact
    // IEEE 754 bits without consuming randomness on the viewing side.
    [[nodiscard]] constexpr std::uint64_t payload() const noexcept {
        const std::uint64_t high = action == WorkstationUse::enchant ? std::bit_cast<std::uint32_t>(pitch) : 0;
        return (high << 32) | static_cast<std::uint8_t>(action);
    }
    bool operator==(const WorkstationEvent&) const = default;
};

[[nodiscard]] constexpr std::optional<WorkstationEvent> workstation_data(const TraceRecord& e) noexcept {
    if (e.kind != TraceKind::workstation_use || e.key.phase != Phase::commands || (e.c & 0xffffff00ULL)) return {};
    const auto action = static_cast<WorkstationUse>(e.c & 255);
    if (action < WorkstationUse::cut || action > WorkstationUse::enchant) return {};
    if (action == WorkstationUse::enchant) {
        const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(e.c >> 32));
        if (!(pitch >= .9f && pitch <= 1.f)) return {};
        return WorkstationEvent{action, pitch};
    }
    if (e.c >> 32) return {};
    return WorkstationEvent{action};
}

} // namespace circuit::contracts
