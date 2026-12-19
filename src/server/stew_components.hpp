// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/components.hpp>

namespace circuit::server {

// The component has no amplifier. The command accepts and drops that
// extra field, but a save containing it would lose data on conversion.
enum class StewForm { command, saved };
[[nodiscard]] std::optional<protocol::Bytes> stew_from_tag(const protocol::nbt::Tag&, StewForm);
[[nodiscard]] std::optional<protocol::nbt::Tag> stew_to_tag(const protocol::ComponentCodec&,
    const contracts::ComponentPatch&, const contracts::ComponentPatch::Added&);

} // namespace circuit::server
