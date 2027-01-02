// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "mount.hpp"
#include "player_spawn.hpp"
#include "rider_stack.hpp"
#include "world_operation.hpp"

namespace circuit::gameplay::operation {
using namespace contracts;

Planned ride(RuleContext& ctx, const RideAction& op) {
    const CommandActorLevel scope(ctx, op.rider.level);
    const auto* body = find_body(ctx, op.rider);
    const auto* user = find_user(ctx, op.rider);
    if (!body && !user) return refused(OperationFault::missing);
    const PlayerKey key{op.rider.high, op.rider.low};
    const auto carrier = body ? ctx.vehicle_of(body->id) : user->avatar->vehicle;
    // The current vehicle is named in the reply, never the requested one.
    const std::vector<double> current{static_cast<double>(carrier.value)};
    if (!op.vehicle) {
        if (!carrier.value) return refused(OperationFault::not_riding);
        Plan plan{true, 1, {0, current}, 1};
        // The rider's level is entered again: a plan runs after its scope.
        plan.apply = [&ctx, level = op.rider.level, id = op.rider.id, key] {
            const CommandActorLevel inside(ctx, level);
            if (id.value) detail::boats::leave_seat(ctx, id);
            else detail::boats::detach(ctx, key, true);
        };
        return plan;
    }
    if (carrier.value) return refused(OperationFault::already_riding, current);
    const auto& target = *op.vehicle;
    if (!target.id.value) return refused(OperationFault::ride_player);
    if (target.level != op.rider.level) return refused(OperationFault::ride_dimension);
    const auto* vehicle = find_body(ctx, target);
    if (!vehicle) return refused(OperationFault::missing);
    for (auto at = target.id; at.value; at = ctx.vehicle_of(at))
        if (at == op.rider.id) return refused(OperationFault::ride_loop);
    // Aboard, the official servers keep a frame or painting at the middle of
    // the block of its seat, and let it drop as an item within 100 ticks
    // (vehicles/things_aboard). Circuit knows it only on its wall.
    if (body && body->hanging()) return refused(OperationFault::unsupported);
    // No saved world has a spectator, a dead player or one who watches the
    // credits in a seat.
    if (user && (user->avatar->game_mode == 3 || user->avatar->living.dead || user->avatar->awaiting_credits))
        return refused(OperationFault::unsupported);
    auto board = [&]() -> detail::boats::Plan {
        detail::boats::Plan own = std::unexpected(ErrorCode::unsupported);
        if (vehicle->is_vehicle())
            own = user ? detail::boats::seat_user(ctx, target.id, key) : detail::boats::seat_creature(ctx, target.id, op.rider.id);
        else if (user && detail::mounts::rideable(vehicle->kind)) own = detail::mounts::board(ctx, *vehicle, key);
        if (own) return own;
        // Anything else sits down all the same, without control over it.
        return user ? detail::stacks::mount(ctx, target.id, key) : detail::stacks::mount(ctx, target.id, op.rider.id);
    }();
    if (!board) return refused(OperationFault::unsupported);
    Plan plan{true, 1};
    plan.apply = [&ctx, level = op.rider.level, key, player = user != nullptr, commit = std::move(*board)] {
        const CommandActorLevel inside(ctx, level);
        if (player && ctx.peek_player(key)->avatar->sleeping_at)
            detail::leave_bed(ctx, key, *ctx.player(key).avatar, detail::WakeReason::interrupted);
        commit();
    };
    return plan;
}
} // namespace circuit::gameplay::operation
