// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include "nether_travel.hpp"

namespace circuit::gameplay::detail {

// The contact was accepted on the preceding eligible turn. Replacing the
// source portal in between does not cancel the transfer.
[[nodiscard]] bool transferring_item(const RuleContext& ctx, const Entity& e);
void item_portal_turn(RuleContext& ctx, Entity& item, Vec3 start);
struct NetherTrip {
    std::optional<NetherOpening> source;
    PortalSearch search;
};

// The world border as it lies in another level of this world.
[[nodiscard]] contracts::BorderEdges arrival_border(const RuleContext& ctx, contracts::DimensionId target);
[[nodiscard]] NetherTrip plan_trip(RuleContext& ctx, const Entity& item);
void request_gate_column(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits,
                         contracts::DimensionId target, const PortalSearch& search);
[[nodiscard]] NetherOpening gate_exit(RuleContext& ctx, const NetherTrip& trip);
[[nodiscard]] BlockState end_portal_block();
void finish_trip(RuleContext& ctx, Entity& item, const NetherTrip& trip);
void request_end_platform(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits);
void request_return_column(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits, BlockPos spawn,
                           contracts::DimensionId level = contracts::DimensionId::overworld);
void return_arrival(RuleContext& ctx, Entity& item, BlockPos spawn, float heading);
void place_end_platform(RuleContext& ctx);
void end_arrival(Entity& item);
void record_arrival(RuleContext& ctx, const Entity& item);

} // namespace circuit::gameplay::detail
