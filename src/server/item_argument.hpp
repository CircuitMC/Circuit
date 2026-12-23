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

// A crafter may omit a stack-size override while retaining a wear limit.
// Inspect those existing results without admitting them as command inputs.
enum class ItemComponentUse { command, inspection };
[[nodiscard]] std::optional<protocol::nbt::Tag> item_components(
    const contracts::ItemStack&, const protocol::ContentTables&, const protocol::ComponentCodec&,
    const protocol::ComponentContext&, ItemComponentUse = ItemComponentUse::command);
// A complete SNBT literal for command storage. Its numeric and array
// forms are separate from the accepted item component subset.
struct MixedList {
    std::size_t offset{};
    protocol::nbt::TagType actual{}, expected{};
};
[[nodiscard]] std::optional<protocol::nbt::Tag> storage_literal(
    std::string_view input, bool modern = false, MixedList* error = nullptr);
// A heterogeneous 772 list stores scalar elements inside single-key
// compounds. Other list elements are ordinary compounds.
[[nodiscard]] const protocol::nbt::Tag& storage_element(const protocol::nbt::Tag&);
[[nodiscard]] protocol::nbt::Tag storage_list(std::vector<protocol::nbt::Tag> elements);
} // namespace circuit::server
