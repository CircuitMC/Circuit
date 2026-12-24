// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/command_block.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <memory>
#include <optional>

namespace circuit::gameplay::command_cell {

using Mode = contracts::CommandBlockMode;
using Memory = contracts::CommandMemory;

// Protocol zero checks the common envelope of a detached column. A
// versioned load also verifies the text representation of both fields.
[[nodiscard]] bool valid_memory(const Memory&, std::int32_t protocol = 0);

[[nodiscard]] inline std::optional<Mode> mode(BlockState state) {
    if (!state.is(BlockType::other)) return {};
    const auto block = registry::block_of(state.registry_state());
    if (!block) return {};
    const auto name = registry::game_name(*block);
    if (name == "command_block") return Mode::redstone;
    if (name == "repeating_command_block") return Mode::automatic;
    if (name == "chain_command_block") return Mode::sequence;
    return {};
}

struct Reply {
    std::int32_t success{};
    contracts::Blob output{};
};

using Record = contracts::CommandRecord;
} // namespace circuit::gameplay::command_cell
