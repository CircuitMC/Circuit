// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::hearts {
using Plan = contracts::Result<std::function<void()>>;
Plan place(RuleContext&, const contracts::SetBlock&, BlockState, bool*);
BlockState placement(RuleContext&, BlockPos, BlockState);
void tick(RuleContext&, BlockPos, BlockState);
void shape(RuleContext&, BlockPos, BlockState);
void remove(RuleContext&, BlockPos, bool by_player);
void struck(RuleContext&, const Entity&);
int signal(RuleContext&, BlockPos);
bool advance(RuleContext&, Entity&);
bool resin(BlockState);
void support(RuleContext&, BlockPos, BlockState);
} // namespace circuit::gameplay::detail::hearts
