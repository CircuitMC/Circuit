// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>

namespace circuit::gameplay {
// Only surfaces with no competing block action can enter a frozen
// launch or tripwire placement. Other surfaces wait for a normal tick.
[[nodiscard]] constexpr bool frozen_plain_surface(BlockState state) noexcept {
    return state.is(BlockType::stone) || state.is(BlockType::glass) ||
           state.is(BlockType::obsidian) || state.is(BlockType::redstone_block);
}
} // namespace circuit::gameplay
