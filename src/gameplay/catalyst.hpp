// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"

namespace circuit::gameplay::detail::catalysts {
bool vein(BlockState);
std::optional<BlockState> mount(RuleContext&, BlockPos, BlockState, const contracts::PlayerUse&);
void support(RuleContext&, BlockPos, BlockState, Direction);
void create(RuleContext&, BlockPos);
void tick(RuleContext&, BlockPos);
void expire(RuleContext&, BlockPos, BlockState);
std::optional<BlockPos> nearest(RuleContext&, contracts::Vec3);
void bloom(RuleContext&, BlockPos, contracts::Vec3, int reward);
bool absorb(RuleContext&, contracts::Vec3, int reward);
} // namespace circuit::gameplay::detail::catalysts
