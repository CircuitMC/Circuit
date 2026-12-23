// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/items.hpp>
#include <cstdint>
#include <limits>

namespace circuit::gameplay::item_wear {

inline int limit(const contracts::ItemStack& stack) noexcept {
    return items::wear_limit(stack);
}

inline bool apply(contracts::ItemStack& stack, std::int32_t amount) noexcept {
    return items::apply_wear(stack, amount);
}

inline bool one(contracts::ItemStack& stack) noexcept {
    return apply(stack, 1);
}

inline bool fits(const contracts::ItemStack& stack, int protocol) noexcept {
    const auto maximum = items::max_damage(stack);
    const int count = items::max_stack(stack);
    return items::valid(stack.item) && stack.count && stack.count <= count &&
           maximum <= std::numeric_limits<std::uint16_t>::max() && items::valid_damage(stack) &&
           (!maximum || count == 1) && (stack.components.empty() || stack.components.protocol() == protocol);
}

} // namespace circuit::gameplay::item_wear
