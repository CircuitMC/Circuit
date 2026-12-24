// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/food.hpp>

namespace circuit::gameplay {
class RuleContext;
struct PlayerAvatar;
struct PlayerInventory;
namespace food {
// Apply a validated meal to a live player. The caller handles the inventory.
void apply(RuleContext&, PlayerAvatar&, const Use&);
// Both consumables and death protection run their effects in list order.
// False means the entire group failed its single probability draw.
bool apply_action(RuleContext&, PlayerAvatar&, const Action&);
// Drinking a potion applies its immediate effects before an explicit
// consumable can remove levels. A lethal hit still needs a death plan.
void instant(RuleContext&, PlayerInventory&, std::uint8_t id, std::int32_t amplifier);
} // namespace food
} // namespace circuit::gameplay
