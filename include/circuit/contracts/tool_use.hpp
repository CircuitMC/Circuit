// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/trace.hpp>

namespace circuit::contracts {

enum class ToolUse : std::uint8_t {
    strip = 1, scrape = 2, wax_off = 3, wax_on = 4, till = 5, flatten = 6, extinguish = 7
};

struct ToolUseEvent {
    ToolUse action{};
    std::uint8_t slot{};
    bool broken{};

    [[nodiscard]] constexpr std::uint64_t payload() const noexcept {
        return static_cast<std::uint8_t>(action) | (std::uint64_t{slot} << 8) | (std::uint64_t{broken} << 16);
    }
    bool operator==(const ToolUseEvent&) const = default;
};

[[nodiscard]] constexpr std::optional<ToolUseEvent> tool_use_data(const TraceRecord& record) noexcept {
    if (record.kind != TraceKind::tool_use || (record.c >> 17)) return {};
    const auto slot = static_cast<std::uint8_t>(record.c >> 8);
    const auto action = static_cast<ToolUse>(record.c & 255);
    if (slot < hotbar_first || slot > offhand_slot || action < ToolUse::strip || action > ToolUse::extinguish)
        return {};
    return ToolUseEvent{action, slot, (record.c >> 16) != 0};
}

} // namespace circuit::contracts
