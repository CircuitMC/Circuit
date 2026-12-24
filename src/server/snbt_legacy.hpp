// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "snbt.hpp"

namespace circuit::server::snbt {
[[nodiscard]] std::expected<Value, CommandFailure> read_legacy(std::string_view text, std::size_t at);
} // namespace circuit::server::snbt
