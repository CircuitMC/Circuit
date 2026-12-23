// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <circuit/gameplay/trial_cell.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::view {

[[nodiscard]] protocol::nbt::Tag trial_data(const contracts::trial::Record&, gameplay::BlockState, const server::Wire&);
[[nodiscard]] std::optional<protocol::nbt::Tag> saved_trial_data(const gameplay::BlockEntity&, contracts::BlockPos,
                                                                 const server::Wire&);

} // namespace circuit::view
