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
// Component bytes on the entities that one viewer is newly shown, at once and
// again with each turn. The queue of a connection holds 16 MiB, which 280
// dropped books of nearly 64 KiB would fill. A thousand mobs in enchanted
// armor carry about 1 MiB. Entities beyond that appear in later turns.
inline constexpr std::size_t entity_components = 4u << 20, entity_refill = 64u << 10;
// Up to this size an entity never waits and does not count.
inline constexpr std::size_t small_entity = 1u << 10;
[[nodiscard]] server::WireStack observed_stack(server::WireStack stack);
} // namespace circuit::view
