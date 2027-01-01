// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_reader.hpp"
#include <circuit/contracts/ids.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::data { class DataPacks; }
namespace circuit::gameplay { struct PlayerInventory; }
namespace circuit::protocol { class ContentTables; struct ComponentContext; }

namespace circuit::server {

struct ItemSlot {
    int number; // Command number, separate from the menu and the receipt.
    bool extra{}; // A protocol 772 body or saddle slot.
    [[nodiscard]] std::optional<std::uint8_t> index(std::uint8_t held) const;
    [[nodiscard]] bool allows(const contracts::ItemStack&) const;
    [[nodiscard]] const contracts::ItemStack* read(const gameplay::PlayerInventory&, std::uint8_t held) const;
};

[[nodiscard]] std::optional<ItemSlot> parse_item_slot(std::string_view word, bool modern);

struct ItemFilter {
    struct Entry {
        std::string_view registry; // A static registry key.
        std::string name;
        std::uint32_t id{};
    };
    std::vector<Entry> registry;
    std::vector<std::string> block_tags;
    // Partial tests of components with their JSON text. They are built for
    // the packs of each invocation, since they may name tags.
    using Test = std::function<bool(const contracts::ItemStack&)>;
    std::vector<std::pair<std::string, std::string>> parts;
    std::vector<CommandFailure> faults; // what to say when one cannot be built
    std::function<bool(const contracts::ItemStack&, const std::vector<Test>& parts)> accept;
};

// A bound matcher borrows the selected pack stack for one invocation.
struct ItemMatcher {
    std::optional<std::uint16_t> item;
    std::optional<std::uint8_t> count;
    const std::vector<std::string>* members{};
    std::shared_ptr<const ItemFilter> filter{};
    std::vector<ItemFilter::Test> parts{};
    [[nodiscard]] bool matches(const contracts::ItemStack&) const;
};

// Compiled commands keep a resource key, never an address in a pack.
struct ItemPredicate {
    std::optional<std::uint16_t> item;
    std::optional<std::uint8_t> count;
    std::string tag;
    std::shared_ptr<const ItemFilter> filter{};
    // Why the packs do not bind a predicate that reads from `start` to `end`.
    [[nodiscard]] CommandFailure unbound(std::size_t start, std::size_t end) const;
    [[nodiscard]] std::optional<ItemMatcher> bind(const data::DataPacks*,
                                                  const protocol::ComponentContext* = nullptr) const;
};

struct ItemPredicateError {
    std::string_view key;
    std::size_t offset;
    std::string name{};
    CommandFailure failure{}; // instead of the fields above when it has a key

    // The failure for a predicate that starts there in the command.
    [[nodiscard]] CommandFailure at(std::size_t start) const;
};

[[nodiscard]] std::expected<ItemPredicate, ItemPredicateError>
parse_item_predicate(std::string_view word, const protocol::ContentTables& tables);

// The v15 parser starts at the predicate and stops before a following
// command argument. It never borrows the input string or the context.
[[nodiscard]] std::expected<ItemPredicate, ItemPredicateError> parse_item_filter(
    std::string_view text, const protocol::ContentTables&, const protocol::ComponentContext*, std::size_t& consumed);

struct ItemSlots {
    int first, last;
    bool extra{}; // Includes the body in armor.* or addresses one extra slot.
    [[nodiscard]] std::optional<int> count(const gameplay::PlayerInventory&, std::uint8_t held,
                                           const ItemMatcher&) const;
};

[[nodiscard]] std::optional<ItemSlots> parse_item_slots(std::string_view word, bool modern);

} // namespace circuit::server
