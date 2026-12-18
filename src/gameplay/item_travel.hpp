// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// The contact was accepted on the preceding eligible turn. Replacing the
// source portal in between does not cancel the transfer.
[[nodiscard]] bool transferring_item(const RuleContext& ctx, const Entity& e);
void item_portal_turn(RuleContext& ctx, Entity& item, Vec3 start);
void request_end_platform(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits);
void request_return_column(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits, BlockPos spawn);
void return_arrival(RuleContext& ctx, Entity& item, BlockPos spawn, float heading);
void place_end_platform(RuleContext& ctx);
void end_arrival(Entity& item);
void record_arrival(RuleContext& ctx, const Entity& item);

} // namespace circuit::gameplay::detail
