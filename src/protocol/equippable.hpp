// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <optional>

namespace circuit::protocol::detail {

std::optional<nbt::Tag> save_equippable(std::int32_t protocol, std::span<const std::byte> value);
std::optional<Bytes> load_equippable(std::int32_t protocol, const nbt::Tag& value);

} // namespace circuit::protocol::detail
