// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <cstdint>

namespace circuit::server::rewards {

// The attribute modifiers of an item without its own component: a list of
// {type, id, amount, operation, slot}, empty for most items.
[[nodiscard]] protocol::nbt::Tag default_attributes(std::uint16_t item, std::int32_t protocol);

} // namespace circuit::server::rewards
