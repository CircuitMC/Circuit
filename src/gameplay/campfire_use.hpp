// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/campfire.hpp>
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::camp {

using Plan = contracts::Result<std::function<void()>>;
std::optional<Plan> interact(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);
void create(RuleContext&, BlockPos);
bool hay(BlockState);
void adjust(RuleContext&, BlockPos, BlockState);
void tick(RuleContext&, BlockPos, BlockState);
BlockState douse(RuleContext&, BlockPos, BlockState);
void ignite(RuleContext&, BlockPos, BlockState);

} // namespace circuit::gameplay::detail::camp
