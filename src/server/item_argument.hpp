// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>
#include <expected>
#include <string_view>

namespace circuit::server {

// The parser consumes one stack, leaving the optional quantity for the
// caller. Offsets are byte positions in the original (unsplit) input.
struct ItemArgument {
    contracts::ItemStack stack;
    std::size_t consumed;
};
struct ItemArgumentError {
    enum Kind { unknown_item, malformed, separator } kind;
    std::size_t offset;
};
[[nodiscard]] std::expected<ItemArgument, ItemArgumentError> item_argument(
    std::string_view input, const protocol::ContentTables&, const protocol::ComponentCodec&,
    const protocol::ComponentContext&);

// Also used when copying a committed source item. Limit the accepted
// component set to what the command can create and faithfully describe.
[[nodiscard]] std::optional<protocol::nbt::Tag> item_components(
    const contracts::ItemStack&, const protocol::ContentTables&, const protocol::ComponentCodec&,
    const protocol::ComponentContext&);
} // namespace circuit::server
