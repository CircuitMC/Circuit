// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include "nether_travel.hpp"
#include "portal_item.hpp"

namespace circuit::gameplay::detail {

// The contact was accepted on the preceding eligible turn. Replacing the
// source portal in between does not cancel the transfer.
[[nodiscard]] bool transferring_item(const RuleContext& ctx, const Entity& e);
void item_portal_turn(RuleContext& ctx, Entity& item, Vec3 start);

struct PortalContact {
    BlockPos cell;
    bool nether{};
    bool gateway{};
};
// The first portal block a body meets on one resolved movement. Gateways
// look for items and slow bodies themselves; only a projectile asks for them.
[[nodiscard]] std::optional<PortalContact> portal_contact(RuleContext& ctx, PortalBody body, Vec3 start, Vec3 end,
                                                          ItemPath path, bool gateways = false);

struct NetherTrip {
    std::optional<NetherOpening> source;
    PortalSearch search;
};

// The world border as it lies in another level of this world.
[[nodiscard]] contracts::BorderEdges arrival_border(const RuleContext& ctx, contracts::DimensionId target);
// The column for bodies that return to the world spawn. The middle of the
// border replaces a spawn outside it (both official servers).
[[nodiscard]] contracts::BlockPos spawn_in_border(const RuleContext& ctx, contracts::BlockPos spawn);
[[nodiscard]] NetherTrip plan_trip(RuleContext& ctx, const Entity& e);
void request_gate_column(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits,
                         contracts::DimensionId target, const PortalSearch& search);
[[nodiscard]] NetherOpening gate_exit(RuleContext& ctx, const NetherTrip& trip);
[[nodiscard]] BlockState end_portal_block();
// Each arrival returns the change of its heading, which its riders share.
float finish_trip(RuleContext& ctx, Entity& e, const NetherTrip& trip);
void request_end_platform(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits);
void request_return_column(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits, BlockPos spawn,
                           contracts::DimensionId level = contracts::DimensionId::overworld);
// False when the exit is too close to the world border to be loaded.
[[nodiscard]] bool request_gateway_column(TicketSet& tickets, Tick now, const contracts::RuleLimits& limits,
                                          contracts::ChunkPos exit, contracts::DimensionId level);
float return_arrival(RuleContext& ctx, Entity& e, BlockPos spawn, float heading);
void place_end_platform(RuleContext& ctx);
float end_arrival(Entity& e);
void record_arrival(RuleContext& ctx, const Entity& item);

} // namespace circuit::gameplay::detail
