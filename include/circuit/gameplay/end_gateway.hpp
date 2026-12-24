// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <optional>

namespace circuit::gameplay::gateway {

struct State {
    std::int64_t age{};
    std::optional<contracts::BlockPos> exit;
    bool exact{};
    // The visual pulse and admission lock are local to the current load.
    // Anvil only stores age, exit coordinates and precision.
    std::uint8_t cooldown{};

    [[nodiscard]] bool valid() const noexcept {
        if (age < 0 || cooldown > 40) return false;
        if (!exit) return !exact;
        return contracts::within_border(*exit) && exit->y >= -4096 && exit->y < 4096;
    }
    bool operator==(const State&) const = default;
};

inline bool block(BlockState s) {
    const auto id = s.is(BlockType::other) ? registry::block_of(s.registry_state()) : std::nullopt;
    return id && registry::game_name(*id) == "end_gateway";
}
} // namespace circuit::gameplay::gateway
