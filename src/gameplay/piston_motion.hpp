// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/physics.hpp>
#include <span>
#include <vector>

namespace circuit::gameplay::detail {
// Whether what moves at `other` lets through a body that the block or arm
// moving at `mover` pushes: itself, and all that is still on its way in the
// same direction (bodies_between, carry_honey).
bool moves_along(RuleContext& ctx, contracts::BlockPos mover, contracts::BlockPos other);

// The boxes a flying body meets and sticks in: those of the block at `pos`,
// and of what moves there, where it stands in its move (lift_kinds_b,
// carry_honey_b). A move has no fixed boxes, so `room` keeps them.
std::span<const registry::Box> boxes_struck(RuleContext& ctx, contracts::BlockPos pos, BlockState s,
                                            std::vector<registry::Box>& room);
}
