// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <string>
#include <string_view>

namespace circuit::server::snbt {
// Single-character continuations at the end of a 1.21.8 value.
[[nodiscard]] std::string suggestions(std::string_view input);
} // namespace circuit::server::snbt
