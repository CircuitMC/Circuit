// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "boat.hpp"

namespace circuit::gameplay::detail::boats {

// Capture before a successful disconnect compacts the occupied seats.
[[nodiscard]] std::vector<Entity> parking(RuleContext&, const contracts::CommandBody&);
void park(RuleContext&, contracts::PlayerKey, std::vector<Entity>, const std::function<void(EntityId)>&);
// One column at border level until the next chunk stage.
[[nodiscard]] bool hold_column(TicketSet&, ChunkPos, contracts::DimensionId, Tick, const contracts::RuleLimits&);
[[nodiscard]] bool hold_root(TicketSet&, ChunkPos, contracts::DimensionId, Tick, const contracts::RuleLimits&);
// `host` is the level of the login, where the vehicle was saved.
[[nodiscard]] std::vector<Entity> resume_root(PlayerInventory&, contracts::DimensionId host, std::uint64_t& next,
                                              const contracts::VersionBundle&);
// Scheduled ticks can move the player before the vehicle enters its level.
void recheck_root(RuleContext&, Entity& hull);

} // namespace circuit::gameplay::detail::boats
