// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_error.hpp"
#include "../server/wire.hpp"
#include <circuit/contracts/border.hpp>
#include <expected>

namespace circuit::view {

// What `worldborder` changes and says: the border after it, unless the command only reads, what every client hears,
// the reply and the result that `execute store` sees.
// Without a wire there is no packet. Only errors of the syntax have a cursor.
struct BorderAnswer {
    std::optional<contracts::WorldBorder> next{};
    std::optional<protocol::Bytes> packet{};
    protocol::nbt::Tag reply{};
    std::int32_t result{};
};
[[nodiscard]] std::expected<BorderAnswer, command_feedback::CommandError>
border_answer(std::string_view command, contracts::Vec3 origin, const contracts::WorldBorder& now, bool modern,
              const server::Wire* = nullptr);
} // namespace circuit::view
