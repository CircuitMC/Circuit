// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <string>
#include <string_view>

namespace circuit::view {
// The item a middle click on this block asks for, both without a namespace.
// A name that no item has means there is nothing to pick.
[[nodiscard]] std::string picked_item(std::string_view block, bool sticky = false);
} // namespace circuit::view
