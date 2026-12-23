// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"

namespace circuit::gameplay::detail::shriek {
void create(RuleContext&, BlockPos);
void tick(RuleContext&, BlockPos, BlockState);
void expire(RuleContext&, BlockPos, BlockState);
void removed(RuleContext&, BlockPos, BlockState, bool destroyed);
void contact(RuleContext&, contracts::PlayerKey, contracts::Vec3 feet);
void player_turn(PlayerInventory&);
void darkness(RuleContext&, contracts::Vec3 source, double radius);
} // namespace circuit::gameplay::detail::shriek
