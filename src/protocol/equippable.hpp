// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <circuit/contracts/equippable.hpp>
#include <optional>

namespace circuit::protocol::detail {

bool put_item_sound(Writer&, std::int32_t protocol, const nbt::Tag&);
bool save_item_sound(nbt::Tag& out, std::int32_t protocol, const contracts::EquipSoundHolder&);

std::optional<nbt::Tag> save_equippable(std::int32_t protocol, std::span<const std::byte> value);
std::optional<Bytes> load_equippable(std::int32_t protocol, const nbt::Tag& value);

} // namespace circuit::protocol::detail
