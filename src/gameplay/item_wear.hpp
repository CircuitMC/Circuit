// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/items.hpp>
#include <cstdint>
#include <limits>

namespace circuit::gameplay::item_wear {

// A limit can be removed independently of the item type. The unbreakable
// marker is component 4 in both supported releases.
inline int limit(const contracts::ItemStack& stack) noexcept {
    const auto maximum = items::max_damage(stack);
    if (maximum <= 0 || stack.empty()) return 0;
    for (const auto& entry : stack.components.added()) if (entry.type == 4) return 0;
    return maximum;
}

// Return whether a slot update is needed. Compare in a wide type before
// incrementing so an already exhausted stack cannot wrap to pristine.
inline bool one(contracts::ItemStack& stack) noexcept {
    const auto maximum = limit(stack);
    if (!maximum) return false;
    if (static_cast<int>(stack.damage) + 1 >= maximum) stack = {};
    else if (stack.damage < std::numeric_limits<std::uint16_t>::max()) ++stack.damage;
    else return false;
    return true;
}

inline bool fits(const contracts::ItemStack& stack, int protocol) noexcept {
    const auto maximum = items::max_damage(stack);
    const int count = items::max_stack(stack);
    return items::valid(stack.item) && stack.count && stack.count <= count &&
           maximum <= std::numeric_limits<std::uint16_t>::max() && stack.damage <= maximum &&
           (!maximum || count == 1) && (stack.components.empty() || stack.components.protocol() == protocol);
}

} // namespace circuit::gameplay::item_wear
