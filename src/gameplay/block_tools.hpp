// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/tool_use.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

struct ToolChange {
    BlockState state;
    contracts::ToolUse action;
    bool drops_roots{};
};

// Resolve against the authoritative hand and block at command execution.
// A missing change leaves other item uses and placement available.
std::optional<ToolChange> block_tool(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);
std::optional<ToolChange> copper_tool(const contracts::VersionBundle&, BlockState, bool wax);
void use_block_tool(RuleContext&, const contracts::PlayerUse&, ToolChange);

} // namespace circuit::gameplay::detail
