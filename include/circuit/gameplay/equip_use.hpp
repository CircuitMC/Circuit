// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <array>
#include <cstdint>
#include <optional>

namespace circuit::gameplay {
struct GameData;

namespace equipment {

// A wearable by right click. Some items fit a slot only through the menu.
[[nodiscard]] std::optional<Slot> on_use(const contracts::ItemStack& hand, const GameData* data = nullptr);

// Use the same slot changes for a player command and its client prediction.
// The source is an inventory slot and held is a hotbar index (0 through 8).
// Successful calls return an unplaced remainder through overflow. A missing
// output refuses that exchange. A rejected swap leaves every slot unchanged.
[[nodiscard]] std::optional<Slot> swap_on_use(
    std::array<contracts::ItemStack, contracts::player_slots>& slots, std::uint8_t from,
    bool survival, const GameData* data, std::uint8_t held,
    contracts::ItemStack* overflow = nullptr);

} // namespace equipment
} // namespace circuit::gameplay
