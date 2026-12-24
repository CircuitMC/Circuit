// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_reader.hpp"
#include <circuit/protocol/nbt.hpp>
#include <cstddef>
#include <expected>
#include <string_view>

namespace circuit::server::snbt {
// Neither version reads a value nested deeper than this.
inline constexpr int max_depth = 512;

// One value of the text form of NBT, and where the text continues.
struct Value {
    protocol::nbt::Tag tag;
    std::size_t end{};
};

// Reads the value at an offset. The cursor of a failure counts from the
// start of the text, as in CommandReader. 1.21.4 turns every number it
// cannot read into a string; 1.21.8 has a grammar with numeric forms,
// escapes and operations, and reports what it expected farthest to the right.
[[nodiscard]] std::expected<Value, CommandFailure> read(std::string_view text, std::size_t at, bool modern);
} // namespace circuit::server::snbt
