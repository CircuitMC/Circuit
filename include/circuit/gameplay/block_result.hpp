// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>

namespace circuit::gameplay {
struct BlockEntity;
namespace command_cell {

// Both the read-only command plan and the delayed placement callback
// project a number through the receiving block's numeric tag reader.
[[nodiscard]] std::optional<contracts::ChangeBlockData> result_change(
    const BlockEntity&, const contracts::StoreBlock&, std::int32_t result);
}
} // namespace circuit::gameplay
