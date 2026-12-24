// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::protocol::detail {
std::optional<nbt::Tag> save_food(std::span<const std::byte>);
std::optional<Bytes> load_food(const nbt::Tag&);
std::optional<nbt::Tag> save_consumable(std::int32_t protocol, std::span<const std::byte>, const ComponentContext&);
std::optional<Bytes> load_consumable(std::int32_t protocol, const nbt::Tag&, const ComponentContext&);
std::optional<nbt::Tag> save_death_protection(std::int32_t, std::span<const std::byte>, const ComponentContext&);
std::optional<Bytes> load_death_protection(std::int32_t, const nbt::Tag&, const ComponentContext&);
} // namespace circuit::protocol::detail
