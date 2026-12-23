// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/gameplay/bell.hpp>

namespace circuit::gameplay::bell {

std::optional<BlockState> mount(RuleContext&, BlockPos, const contracts::PlayerUse&);
void adjust(RuleContext&, BlockPos, BlockState, contracts::Direction changed);
void power(RuleContext&, BlockPos, BlockState);
void ring(RuleContext&, BlockPos, contracts::Direction face, contracts::PlayerKey actor = {});
void impact(RuleContext&, BlockPos, contracts::Vec3 hit, int axis, contracts::Vec3 velocity);

} // namespace circuit::gameplay::bell
