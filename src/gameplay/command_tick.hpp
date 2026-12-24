// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/command_cell.hpp>
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::command_cell {

using Plan = contracts::Result<std::function<void()>>;
[[nodiscard]] Plan change(RuleContext&, const contracts::ChangeBlockData&);
[[nodiscard]] Plan edit(RuleContext&, const contracts::EditCommandBlock&);
[[nodiscard]] Plan place(RuleContext&, const contracts::SetBlock&, BlockState, bool* changed);
void create(RuleContext&, BlockPos, BlockState);
void neighbor(RuleContext&, BlockPos, BlockState);
void tick(RuleContext&, BlockPos, BlockState);
void vehicle(RuleContext&, EntityId, bool activated);
[[nodiscard]] std::int32_t strength(RuleContext&, BlockPos);

} // namespace circuit::gameplay::command_cell
