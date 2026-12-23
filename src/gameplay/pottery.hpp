// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <functional>

namespace circuit::gameplay::detail::pottery {

using Plan = contracts::Result<std::function<void()>>;
std::optional<Plan> interact(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);
void create(RuleContext&, BlockPos);
std::optional<BlockEntity> prepare(RuleContext&, const ItemStack&);
void install(RuleContext&, BlockPos, const BlockEntity&);
BlockState struck(RuleContext&, BlockState, const ItemStack&);
std::vector<ItemStack> drops(RuleContext&, BlockPos, BlockState);
bool shatter(RuleContext&, BlockPos);

} // namespace circuit::gameplay::detail::pottery
