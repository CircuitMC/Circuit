// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::protocol::detail {

bool instrument_fields(std::int32_t protocol, std::span<const std::byte> value);
std::optional<nbt::Tag> save_instrument(std::int32_t protocol, std::span<const std::byte>, const ComponentContext&);
std::optional<Bytes> load_instrument(std::int32_t protocol, const nbt::Tag&, const ComponentContext&);
std::optional<nbt::Tag> save_use_cooldown(std::span<const std::byte>);
std::optional<Bytes> load_use_cooldown(const nbt::Tag&);

} // namespace circuit::protocol::detail
