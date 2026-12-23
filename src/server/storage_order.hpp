// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <span>
#include <string>
#include <vector>

namespace circuit::server {
// Iteration order of fresh Java string maps and sets. The caller passes
// distinct keys in insertion order. The indices refer to the input.
[[nodiscard]] std::vector<std::size_t> storage_key_order(std::span<const std::string> keys, bool compact);

// Rendering a fresh disk read and copying a legacy compound use
// different initial bucket counts. Primitive arrays keep their order.
[[nodiscard]] protocol::nbt::Tag storage_order(const protocol::nbt::Tag& value, bool compact,
                                                bool recursive = true);
} // namespace circuit::server
