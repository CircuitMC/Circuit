// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "boat.hpp"

namespace circuit::gameplay::detail::boats {

// Capture before a successful disconnect compacts the occupied seats.
[[nodiscard]] std::vector<Entity> parking(RuleContext&, const contracts::CommandBody&);
void park(RuleContext&, contracts::PlayerKey, std::vector<Entity>, const std::function<void(EntityId)>&);
[[nodiscard]] bool hold_root(TicketSet&, ChunkPos, contracts::DimensionId, Tick, const contracts::RuleLimits&);
[[nodiscard]] std::vector<Entity> resume_root(PlayerInventory&, std::uint64_t& next);

} // namespace circuit::gameplay::detail::boats
