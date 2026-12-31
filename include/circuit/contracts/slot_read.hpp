// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>

namespace circuit::contracts {

// The player slot that a planned write was computed from. Earlier commands of
// the same tick can empty or change it: the player dies, throws the stack or
// receives more. A write that names its read is refused then, because it would
// bring back what is gone or remove what is new.
struct SlotRead {
    PlayerKey player;
    std::uint8_t slot{}; // numbered as in SetPlayerSlot: body, ender storage or extra equipment
    ItemStack stack;     // what the planner saw
    // Wear is no new item, so armor hit in between still counts as the same.
    [[nodiscard]] bool still(const ItemStack& now) const noexcept {
        if (stack.empty() || now.empty()) return stack.empty() && now.empty();
        return stack.item == now.item && stack.count == now.count && stack.components == now.components;
    }
    bool operator==(const SlotRead&) const = default;
};

} // namespace circuit::contracts
