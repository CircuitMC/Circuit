// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::signs {
using Plan = contracts::Result<std::function<void()>>;
std::optional<BlockState> mount(RuleContext&, BlockPos, BlockState initial, const contracts::PlayerUse&);
bool extend(BlockState clicked, contracts::Direction face, const ItemStack& held);
void support_change(RuleContext&, BlockPos, BlockState, contracts::Direction);
void create(RuleContext&, BlockPos);
void placed(RuleContext&, BlockPos, BlockState, const contracts::PlayerUse&);
void tick(RuleContext&, BlockPos);
Plan submit(RuleContext&, const contracts::PlayerSignUpdate&);
Plan interact(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);
} // namespace circuit::gameplay::detail::signs
