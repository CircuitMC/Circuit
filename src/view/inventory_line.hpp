// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/item_predicate.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/protocol/nbt.hpp>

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
} // namespace circuit::view
