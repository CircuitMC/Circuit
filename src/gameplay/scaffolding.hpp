// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/scaffolding.hpp>
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::scaffold {
using Plan = contracts::Result<std::function<void()>>;
Plan place(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);
void tick(RuleContext&, BlockPos, BlockState);
std::optional<BlockState> landing(RuleContext&, BlockPos, BlockState, BlockState);
} // namespace circuit::gameplay::scaffold
