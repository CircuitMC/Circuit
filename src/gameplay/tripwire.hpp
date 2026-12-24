// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"

namespace circuit::gameplay::detail::hooks {

bool hook(BlockState s);
bool strand(BlockState s);
std::uint8_t signal(BlockState s, std::optional<Direction> direct);
std::optional<BlockState> place(RuleContext&, BlockPos, BlockState, Direction);
void link(RuleContext&, BlockPos, BlockState);
void placed(RuleContext&, BlockPos, BlockState);
void removed(RuleContext&, BlockPos, BlockState);
void shape(RuleContext&, BlockPos, BlockState, Direction);
void touch(RuleContext&, BlockPos, BlockState, const physics::Aabb&);
void tick(RuleContext&, BlockPos, BlockState);

} // namespace circuit::gameplay::detail::hooks
