// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/cake_use.hpp>
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::cake {

using Plan = contracts::Result<std::function<void()>>;
std::optional<Plan> interact(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);
bool active(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&);
bool placeable(std::uint32_t block);
bool stacks(std::uint32_t block, BlockState here, const contracts::PlayerUse&);
bool supported(RuleContext&, BlockPos, BlockState);
BlockState placed(BlockState initial, BlockState here);
void placement(RuleContext&, const contracts::PlayerUse&, BlockPos, BlockState);
std::optional<std::uint8_t> signal(BlockState);
std::optional<contracts::ItemStack> candles(BlockState);

} // namespace circuit::gameplay::detail::cake
