// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::server {

// A saved effect holds a Byte amplifier and an explicit icon flag.
// Commands also accept a preset name instead of a compound.
enum class PotionForm { command, saved, drink_command, drink_saved };
// Projectiles retain their stricter duration and amplifier checks.
[[nodiscard]] PotionForm potion_form(std::uint16_t item, bool saved) noexcept;
[[nodiscard]] std::optional<protocol::Bytes> potion_from_tag(const protocol::nbt::Tag&, PotionForm);
[[nodiscard]] std::optional<protocol::nbt::Tag> potion_to_tag(const protocol::ComponentCodec&,
    const contracts::ComponentPatch&, const contracts::ComponentPatch::Added&, PotionForm);

} // namespace circuit::server
