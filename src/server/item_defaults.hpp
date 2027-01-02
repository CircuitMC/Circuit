// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::server::item_defaults {

// The value that an unpatched item has of the components no other helper
// knows: tools, weapons, armor and the other fields of one item or few.
[[nodiscard]] std::optional<protocol::Bytes> value(std::uint16_t item, std::string_view key, const protocol::ComponentCodec&,
                                                   const protocol::ComponentContext&);
[[nodiscard]] bool present(std::uint16_t item, std::string_view key, std::int32_t protocol);

} // namespace circuit::server::item_defaults
