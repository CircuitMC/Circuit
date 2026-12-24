// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/items.hpp>
#include <span>
#include <vector>

namespace circuit::gameplay { struct GameData; }

namespace circuit::gameplay::bundles {

// A bundle_contents component on another item contributes to its weight
// inside a bag, but does not grant menu or use behaviour.
[[nodiscard]] inline bool item(std::uint16_t id) noexcept {
    if (id == items::bundle) return true;
    const auto* info = items::info(id);
    return info && info->name.ends_with("_bundle");
}

[[nodiscard]] inline bool enabled(const contracts::ItemStack& stack) noexcept {
    const auto& patch = stack.components;
    if (patch.empty()) return item(stack.item);
    if (!item(stack.item) || (patch.protocol() != 769 && patch.protocol() != 772)) return false;
    const int type = patch.protocol() == 769 ? 40 : 41;
    for (const auto id : patch.removed())
        if (id == type) return false;
    return true;
}

// The contents of an empty bundle after each stack is put in, the last on
// top. What does not fit stays out.
[[nodiscard]] std::vector<contracts::ItemStack> filled(const GameData&, std::span<const contracts::ItemStack>);

} // namespace circuit::gameplay::bundles
