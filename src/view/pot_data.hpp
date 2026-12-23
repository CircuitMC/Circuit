// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace circuit::view {

// Queries expose the saved source. A tile packet may only reveal
// a resolved item and the side of a partial excavation.
[[nodiscard]] std::optional<protocol::nbt::Tag> excavation_data(const contracts::Brushable&, const server::Wire&,
                                                              std::optional<contracts::BlockPos> = {});

// A tile update contains only the item and faces. A block query also
// includes the saved identification, position and component map.
[[nodiscard]] std::optional<protocol::nbt::Tag> pot_data(const gameplay::BlockEntity&, const server::Wire&,
                                                        std::optional<contracts::BlockPos> = {});

} // namespace circuit::view
