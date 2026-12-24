// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/equippable.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <array>
#include <cstdint>
#include <optional>

namespace circuit::gameplay {
struct GameData;

namespace equipment {

// Effective player slot for the equipment component on a dispensed
// item. The dispenser checks its special item behaviors separately.
[[nodiscard]] std::optional<contracts::EquipSlot> on_dispense(
    const contracts::ItemStack& item, std::int32_t protocol, const GameData* data);
[[nodiscard]] std::optional<Slot> personal_slot(contracts::EquipSlot slot) noexcept;

// A wearable by right click. Some items fit a slot only through the menu.
[[nodiscard]] std::optional<Slot> on_use(const contracts::ItemStack& hand, const GameData* data = nullptr);

// Body and saddle are equipment packet indices 6 and 7. They occupy
// separate receipt numbers and are never indexed into the inventory menu.
[[nodiscard]] bool accepts_extra(std::uint8_t receipt, const contracts::ItemStack& stack);
[[nodiscard]] std::optional<std::uint8_t> extra_on_use(
    const contracts::ItemStack& hand, const GameData* data = nullptr);
[[nodiscard]] std::optional<std::uint8_t> swap_extra_on_use(
    std::array<contracts::ItemStack, contracts::player_slots>& slots,
    std::array<contracts::ItemStack, contracts::extra_equipment_slots>& extra,
    std::uint8_t from, bool survival, const GameData* data, std::uint8_t held,
    contracts::ItemStack* overflow = nullptr);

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
