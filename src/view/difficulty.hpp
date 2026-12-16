// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <array>
#include <string_view>

namespace circuit::view {
// In wire order, also the literal order in both command trees.
inline constexpr std::array<std::string_view, 4> difficulty_names{"peaceful", "easy", "normal", "hard"};
} // namespace circuit::view
