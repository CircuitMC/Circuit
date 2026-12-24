// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <optional>

// The item slots of entities that are not players, by the numbers of the item
// command: 0 and up for contents, 98 and 99 for the hands, 100 to 103 from
// feet to head, 105 for the body, 106 (400 in 1.21.4) for a saddle, 300 and up
// for what a villager carries, 499 for the chest of a donkey and 500 and up
// for the load in it.
namespace circuit::gameplay {
// Nothing for a slot that this entity does not have.
[[nodiscard]] std::optional<ItemStack> actor_item(const Entity&, int slot);
enum class SlotChange : std::uint8_t { done, refused, unsupported };
// Unsupported: the official servers could do it, but Circuit cannot keep it.
[[nodiscard]] SlotChange set_actor_item(Entity&, int slot, const ItemStack&, std::int32_t protocol);
} // namespace circuit::gameplay
