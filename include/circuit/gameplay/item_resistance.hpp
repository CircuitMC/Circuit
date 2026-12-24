// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/item_ids.hpp>
#include <string_view>

namespace circuit::gameplay::items {
// Prototype tags observed by removing damage_resistant on every item in
// both releases. The upgrade template has no built-in fire resistance.
[[nodiscard]] constexpr std::string_view native_resistance(std::uint16_t item) noexcept {
    switch (item) {
    case nether_star: return "minecraft:is_explosion";
    case ancient_debris: case netherite_axe: case netherite_block: case netherite_boots:
    case netherite_chestplate: case netherite_helmet: case netherite_hoe: case netherite_ingot:
    case netherite_leggings: case netherite_pickaxe: case netherite_scrap: case netherite_shovel:
    case netherite_sword: return "minecraft:is_fire";
    default: return {};
    }
}
} // namespace circuit::gameplay::items
