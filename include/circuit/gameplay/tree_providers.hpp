// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <string_view>

namespace circuit::gameplay::tree_providers {

// Append only. Compact grove descriptors refer to these lists by index.
// They select materials independently of the trunk and crown geometry.
inline constexpr std::array log_names{
    "minecraft:oak_log", "minecraft:birch_log", "minecraft:spruce_log", "minecraft:jungle_log",
    "minecraft:acacia_log", "minecraft:dark_oak_log", "minecraft:cherry_log", "minecraft:pale_oak_log",
    "minecraft:mangrove_log"};
inline constexpr std::array leaf_names{
    "minecraft:oak_leaves", "minecraft:birch_leaves", "minecraft:spruce_leaves", "minecraft:jungle_leaves",
    "minecraft:acacia_leaves", "minecraft:dark_oak_leaves", "minecraft:cherry_leaves", "minecraft:pale_oak_leaves",
    "minecraft:mangrove_leaves", "minecraft:azalea_leaves", "minecraft:flowering_azalea_leaves"};

inline bool accepts(const auto& names, std::string_view qualified) noexcept {
    return std::ranges::find(names, qualified) != names.end();
}

// The block registry returns the path within the minecraft namespace.
inline bool accepts_path(const auto& names, std::string_view path) noexcept {
    return std::ranges::any_of(names, [&](std::string_view name) {
        return name.substr(std::string_view("minecraft:").size()) == path;
    });
}

} // namespace circuit::gameplay::tree_providers
