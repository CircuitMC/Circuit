// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::protocol::detail {

std::optional<nbt::Tag> save_actions(Reader&, std::int32_t protocol, const ComponentContext&);
bool load_actions(Writer&, std::int32_t protocol, const nbt::Tag*, const ComponentContext&);

} // namespace circuit::protocol::detail
