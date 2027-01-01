// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_reader.hpp"
#include <circuit/protocol/components.hpp>
#include <optional>
#include <string_view>

namespace circuit::server {

// Why the official servers refuse the value of an item component in a
// command, from recorded answers. Ask only after the value was refused: a
// fault that no recording shows gets a general text.
[[nodiscard]] CommandFailure component_fault(std::string_view key, const protocol::nbt::Tag& value, const protocol::ComponentCodec&,
                                             const protocol::ComponentContext&, std::size_t cursor);

// The same for the partial test of a component, if the reason is known.
[[nodiscard]] std::optional<CommandFailure> component_test_fault(std::string_view key, const protocol::nbt::Tag& value, const protocol::ComponentCodec&,
                                                  const protocol::ComponentContext&, std::size_t cursor);

} // namespace circuit::server
