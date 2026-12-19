// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::server {

// A saved effect holds a Byte amplifier and an explicit icon flag.
// Commands also accept a preset name instead of a compound.
enum class PotionForm { command, saved };
[[nodiscard]] std::optional<protocol::Bytes> potion_from_tag(const protocol::nbt::Tag&, PotionForm);
[[nodiscard]] std::optional<protocol::nbt::Tag> potion_to_tag(const protocol::ComponentCodec&,
    const contracts::ComponentPatch&, const contracts::ComponentPatch::Added&, PotionForm);

} // namespace circuit::server
