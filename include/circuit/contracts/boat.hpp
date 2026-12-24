// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <string_view>

namespace circuit::contracts {

inline constexpr std::array<std::string_view, 10> boat_types{"minecraft:oak_boat", "minecraft:spruce_boat", "minecraft:birch_boat",
                                                              "minecraft:jungle_boat", "minecraft:acacia_boat", "minecraft:cherry_boat",
                                                              "minecraft:dark_oak_boat", "minecraft:mangrove_boat", "minecraft:pale_oak_boat",
                                                              "minecraft:bamboo_raft"};
inline constexpr std::array<std::string_view, 10> chest_boat_types{
    "minecraft:oak_chest_boat", "minecraft:spruce_chest_boat", "minecraft:birch_chest_boat",
    "minecraft:jungle_chest_boat", "minecraft:acacia_chest_boat", "minecraft:cherry_chest_boat",
    "minecraft:dark_oak_chest_boat", "minecraft:mangrove_chest_boat", "minecraft:pale_oak_chest_boat",
    "minecraft:bamboo_chest_raft"};

} // namespace circuit::contracts
