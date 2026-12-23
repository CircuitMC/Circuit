// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>
#include <circuit/auth/json.hpp>

namespace circuit::server::item_metadata {

[[nodiscard]] protocol::nbt::Tag display_text(const auth::Json&);
[[nodiscard]] protocol::nbt::Tag text_fields(const protocol::nbt::Tag&);
[[nodiscard]] std::optional<protocol::Bytes> text_value(const protocol::ComponentCodec&, std::uint16_t,
                                                       const protocol::nbt::Tag&, const protocol::ComponentContext&);

} // namespace circuit::server::item_metadata
