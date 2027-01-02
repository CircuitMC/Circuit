// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/item_predicate.hpp"
#include "command_error.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/protocol/nbt.hpp>
#include <ranges>

namespace circuit::server { class Wire; }
namespace circuit::protocol { class ContentTables; }
namespace circuit::view {

[[nodiscard]] protocol::nbt::Tag loot_success(std::uint32_t count, const contracts::ItemStack& single,
    const protocol::ContentTables& tables, const server::Wire& wire);

// The bracketed name of a stack, as the item command shows it.
[[nodiscard]] protocol::nbt::Tag stack_label(const contracts::ItemStack&, bool modern,
    const protocol::ContentTables&, const server::Wire*);

// Token views and spans borrow their caller's command and word list.
struct Replacement {
    server::ItemSlot destination;
    contracts::ItemStack stack{};
    std::string_view source{};
    server::ItemSlot origin{};
    std::span<const std::string_view> block{}, target{};
    std::string_view modifier{};
    bool changes_copy{}; // the modifier is for the copied stack
};
[[nodiscard]] std::optional<Replacement> replacement_line(std::string_view line,
    std::span<const std::string_view> args, const server::Wire&, bool read_container, bool write_container);

struct InventoryLine {
    std::optional<contracts::ItemStack> give{};
    server::ItemMatcher filter{};
    int count{};
};

// The caller resolves the selector in the current execution frame.
// Use the same count, predicate and component syntax as direct input.
[[nodiscard]] std::optional<InventoryLine> inventory_line(std::string_view line,
    const server::Wire& wire, const data::DataPacks* packs);

// Why the give or clear statement at `start` of a command cannot be read.
[[nodiscard]] std::optional<command_feedback::CommandError> inventory_fault(std::string_view command, std::size_t start,
    const server::Wire& wire, const data::DataPacks* packs);

// The slots /clear visits, in its order: the hotbar, the main part, armor
// from the feet, the off hand, body and saddle, then the own crafting grid
// and the stack on the cursor. A menu that is open does not matter,
// and what lies in it stays (menus/item_commands on both official servers).
[[nodiscard]] constexpr auto cleared_slots(bool extra, bool carried) {
    return std::views::iota(0, 48) | std::views::filter([=](int i) { return (i != 41 && i != 42) || extra; }) |
           std::views::take_while([=](int i) { return i < 43 || carried; }) | std::views::transform([](int i) {
        using namespace contracts;
        return static_cast<std::uint8_t>(i < 9 ? hotbar_first + i : i < 36 ? i : i < 40 ? 44 - i : i == 40 ? offhand_slot :
                                         i < 43 ? extra_equipment_first + i - 41 : i < 47 ? i - 42 : player_slots);
    });
}

template <class Inventory>
[[nodiscard]] constexpr auto& cleared_stack(Inventory& inventory, std::uint8_t slot) {
    return slot == contracts::player_slots ? inventory.cursor :
           slot >= contracts::extra_equipment_first ? inventory.extra_equipment[slot - contracts::extra_equipment_first] :
                                                      inventory.slots[slot];
}
} // namespace circuit::view
