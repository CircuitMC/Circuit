// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::server {

// How chat shows a stack: the text between the brackets, in italics for a
// custom name, and the colour of its rarity. The replies of official servers
// in tests/fixtures/commands/talk_components-* are the expected values.
struct ItemName {
    protocol::nbt::Tag text{};
    bool custom{};
    std::string_view color{"white"};
};
[[nodiscard]] ItemName item_name(const contracts::ItemStack&, const protocol::ContentTables&,
                                 const protocol::ComponentCodec&, const protocol::ComponentContext&);

} // namespace circuit::server
