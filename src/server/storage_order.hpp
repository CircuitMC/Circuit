// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>

namespace circuit::server {
// Rendering a fresh disk read and copying a legacy compound use
// different initial bucket counts. Primitive arrays keep their order.
[[nodiscard]] protocol::nbt::Tag storage_order(const protocol::nbt::Tag& value, bool compact,
                                                bool recursive = true);
} // namespace circuit::server
