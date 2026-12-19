// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/food.hpp>

namespace circuit::gameplay {
class RuleContext;
struct PlayerAvatar;
namespace food {
// Apply a validated meal to a live player. The caller handles the inventory.
void apply(RuleContext&, PlayerAvatar&, const Use&);
} // namespace food
} // namespace circuit::gameplay
