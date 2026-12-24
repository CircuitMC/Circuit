// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>
#include <circuit/auth/json.hpp>
#include <optional>

namespace circuit::server::item_metadata {

// Reads text as a data pack writes it; nothing when the clients of `protocol`
// would not take it (text_admission.hpp).
[[nodiscard]] std::optional<protocol::nbt::Tag> pack_text(const auth::Json&, std::int32_t protocol);
// The same with an empty text instead of nothing.
[[nodiscard]] protocol::nbt::Tag display_text(const auth::Json&, std::int32_t protocol);
[[nodiscard]] protocol::nbt::Tag text_fields(const protocol::nbt::Tag&);
// Reads the saved form: a string of JSON in 1.21.4, a component later.
// `structured` text is a component in both releases.
[[nodiscard]] std::optional<protocol::Bytes> text_value(const protocol::ComponentCodec&, std::uint16_t,
                                                       const protocol::nbt::Tag&, const protocol::ComponentContext&,
                                                       bool structured = false);

} // namespace circuit::server::item_metadata
