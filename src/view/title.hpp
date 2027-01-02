// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include "command_error.hpp"
#include <expected>
#include <functional>
#include <optional>
#include <string_view>

namespace circuit::view {

// Parse one component and diagnose offsets in the original command. Without
// a resolver a component may hold only what every reader sees alike.
[[nodiscard]] std::expected<protocol::nbt::Tag, command_feedback::CommandError>
command_component(std::string_view args, std::size_t cursor, bool modern, const ResolveText* resolve = nullptr);

// How much of a text is its first component.
[[nodiscard]] std::expected<std::size_t, command_feedback::CommandError>
component_length(std::string_view text, std::size_t offset, bool modern);

// What a component says, with the parts that name selectors, scores or data as they are written. Teams and objectives
// keep such parts.
[[nodiscard]] std::expected<protocol::nbt::Tag, command_feedback::CommandError>
written_component(std::string_view args, std::size_t cursor, bool modern);

// The payload starts with a subcommand, after the single player argument.
// The offset is its byte position in the command before any tokenization.
[[nodiscard]] std::expected<protocol::Bytes, command_feedback::CommandError>
title_update(const server::Wire& wire, std::string_view payload, std::size_t offset = 0, const ResolveText* resolve = nullptr);

// What is wrong with the text of a tellraw, title or bossbar command that
// starts at this byte of a longer command.
[[nodiscard]] std::optional<command_feedback::CommandError>
message_fault(const server::Wire& wire, std::string_view command, std::size_t start);

} // namespace circuit::view
