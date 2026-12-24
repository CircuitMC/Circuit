// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <optional>

namespace circuit::server {

// The saved block predicate embeds one compound as a string. A conversion
// must preserve every numeric type, list element and array discriminator.
std::optional<std::string> predicate_snbt(const protocol::nbt::Tag&, bool modern);

// Function macros use compact SNBT for composite arguments. Logical
// list elements can have different types on the newer protocol.
std::optional<std::string> macro_snbt(const protocol::nbt::Tag&, bool modern);

} // namespace circuit::server
