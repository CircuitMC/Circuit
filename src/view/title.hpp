// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include "command_error.hpp"
#include <expected>
#include <string_view>

namespace circuit::view {

// Parse one literal component and diagnose offsets in the original command.
[[nodiscard]] std::expected<protocol::nbt::Tag, command_feedback::CommandError>
command_component(std::string_view args, std::size_t cursor, bool modern);

// The payload starts with a subcommand, after the single player argument.
// The offset is its byte position in the command before any tokenization.
[[nodiscard]] std::expected<protocol::Bytes, command_feedback::CommandError>
title_update(const server::Wire& wire, std::string_view payload, std::size_t offset = 0);

} // namespace circuit::view
