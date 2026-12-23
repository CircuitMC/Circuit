// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <cstddef>

namespace circuit::view {
// Component bytes of one stack that a player or a command may supply. The
// rules can make larger ones, such as the item of a full shulker box.
inline constexpr std::size_t max_stack_components = 1u << 20;
// Beyond this, a stack is sent without its components in packets that show
// it on an entity, or once per action. Each packet can hold several stacks
// or go to many recipients, and none of them asked for it.
inline constexpr std::size_t observed_components = 64u << 10;
[[nodiscard]] server::WireStack observed_stack(server::WireStack stack);
} // namespace circuit::view
