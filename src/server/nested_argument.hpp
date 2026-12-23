// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_nested.hpp"

namespace circuit::server {
struct ItemFilter;

namespace nested_argument {

[[nodiscard]] bool has_default(std::uint16_t item, std::string_view key);
[[nodiscard]] bool matches_default(std::uint16_t item, std::string_view key, std::span<const std::byte> value,
                                   std::int32_t version);

// Share a slot and byte budget across all the components of one command.
// Only a compiled predicate records registry entries for its next bind.
struct Components {
    const protocol::ContentTables& tables;
    const protocol::ComponentCodec& codec;
    const protocol::ComponentContext& context;
    ItemFilter* filter{};
    anvil::nested::Budget budget{};
    bool inspect_existing{};
    // Built-in templates hold enchanted stacks. Command stacks do not read them.
    bool enchanted{};

    // One nonempty equipment item. Missing count means one. An explicit
    // count must be integral and fit the item after applying its patch.
    [[nodiscard]] std::optional<contracts::ItemStack> stack(const protocol::nbt::Tag&);
    [[nodiscard]] std::optional<protocol::Bytes> encode(anvil::nested::Layout, const protocol::nbt::Tag&);
    [[nodiscard]] std::optional<protocol::nbt::Tag> describe(anvil::nested::Layout, const protocol::Bytes&);

private:
    using Cursor = anvil::nested::Cursor;
    using Layout = anvil::nested::Layout;
    using Tag = protocol::nbt::Tag;
    using ItemStack = contracts::ItemStack;

    std::optional<protocol::Bytes> read(Layout, const Tag&, Cursor);
    std::optional<ItemStack> child(const Tag&, Cursor);
    std::optional<protocol::Bytes> component(std::uint16_t, const Tag&, Cursor);
    std::optional<Tag> write(Layout, const protocol::Bytes&, Cursor);
    std::optional<Tag> fields(const ItemStack&, Cursor);
};

} // namespace nested_argument
} // namespace circuit::server
