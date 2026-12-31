// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "boat.hpp"
#include <map>
#include <optional>

namespace circuit::gameplay::detail::boats {

// Capture before a successful disconnect compacts the occupied seats.
[[nodiscard]] std::vector<Entity> parking(RuleContext&, const contracts::CommandBody&);
void park(RuleContext&, contracts::PlayerKey, std::vector<Entity>, const std::function<void(EntityId)>&);
// One column at border level until the next chunk stage.
[[nodiscard]] bool hold_column(TicketSet&, ChunkPos, contracts::DimensionId, Tick, const contracts::RuleLimits&);
[[nodiscard]] bool hold_root(TicketSet&, ChunkPos, contracts::DimensionId, Tick, const contracts::RuleLimits&);
// A vehicle that came back for a player who is no longer in its seat. It
// enters `host`, the level of the login, without them.
struct Stray {
    contracts::DimensionId host{};
    std::vector<Entity> group;
};
// `returning` holds the players who came back in this batch. Their vehicles
// enter at its end, and a freeze can put that off for as long as it lasts.
// Run before each login and logout.
[[nodiscard]] std::optional<Stray> left_behind(RuleContext&, const contracts::CommandBody&,
                                               const std::map<contracts::PlayerKey, contracts::DimensionId>& returning);
// Gives the group the numbers under which it is about to enter its level.
[[nodiscard]] std::vector<Entity> resume_root(std::vector<Entity> group, std::uint64_t& next, const contracts::VersionBundle&);
// When it enters: links the player who still sits there, or empties the seat.
void seat_returned(RuleContext&, Entity& hull);

} // namespace circuit::gameplay::detail::boats
