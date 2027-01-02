// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <expected>
#include <functional>
#include <optional>
#include <string_view>

namespace circuit::view::command_feedback {

// System suggestions must never echo text rejected by the chat layer.
[[nodiscard]] bool illegal_chat_text(std::string_view text);

// A syntax error points into the original command in UTF-8 bytes.
// A failed execution has no cursor and sends only its translated reason.
struct CommandError {
    protocol::nbt::Tag reason;
    std::optional<std::size_t> cursor{};
    bool operator==(const CommandError&) const = default;
};

struct Diagnostic {
    protocol::nbt::Tag message;
    std::optional<protocol::nbt::Tag> context;
};

[[nodiscard]] Diagnostic diagnostic(std::string_view command, const CommandError& error, bool modern);

} // namespace circuit::view::command_feedback

namespace circuit::view {
// Gives a component that names selectors, scores or data its final text.
using ResolveText = std::function<std::expected<protocol::nbt::Tag, command_feedback::CommandError>(const protocol::nbt::Tag&)>;
} // namespace circuit::view
