// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "mount.hpp"
#include "entity_travel.hpp"
#include "world_operation.hpp"
#include <map>

// `teleport` and `rotate` for entities that are not players.
namespace circuit::gameplay::operation {
using namespace contracts;
namespace {
// Everybody above a body that `tp` turns is turned by the same angles, the
// riders of riders too (vehicles/told). `rotate` turns the body alone.
void turn_with_riders(RuleContext& ctx, EntityId id, MoveActors::Look to, bool alone) {
    auto& body = *ctx.entity(id);
    const MoveActors::Look from{detail::travel::yaw(body), detail::travel::pitch(body)};
    (void)detail::travel::look(body, to.yaw, to.pitch);
    if (alone) return;
    const auto turned = [&](float yaw, float pitch) {
        return MoveActors::Look{yaw + (to.yaw - from.yaw), std::clamp(pitch + (to.pitch - from.pitch), -90.f, 90.f)};
    };
    const auto riders = detail::travel::riders(body);
    for (const auto key : detail::travel::seated_players(body)) {
        const auto* rider = ctx.peek_player(key);
        if (!rider || !rider->avatar || rider->avatar->vehicle != id) continue;
        auto& avatar = *ctx.player(key).avatar;
        const auto now = turned(avatar.yaw, avatar.pitch);
        avatar.yaw = now.yaw;
        avatar.pitch = now.pitch;
    }
    for (const auto rider : riders)
        if (const auto* e = ctx.peek_entity(rider))
            turn_with_riders(ctx, rider, turned(detail::travel::yaw(*e), detail::travel::pitch(*e)), false);
}

void place(Entity& body, Vec3 to) {
    body.position = to;
    // The fall ends here, and with it the vertical speed.
    body.fall_distance = 0;
    body.velocity.y = 0;
    body.on_ground = true;
    if (body.exhibition()) body.exhibit().object.flags |= Exhibit::grounded;
}

// The trip that an item began at a portal of the level it leaves. The wait
// before its next trip stays.
void forget_gate(Entity& body) {
    if (body.kind == EntityKind::item) body.item().portal = {false, body.item().portal.cooldown};
}
} // namespace

Planned move(RuleContext& ctx, const MoveActors& op) {
    const auto level = op.targets.front().level;
    const CommandActorLevel scope(ctx, level);
    for (std::size_t i = 0; i < op.targets.size(); ++i) {
        const auto* body = find_body(ctx, op.targets[i]);
        if (!body) return refused(OperationFault::missing);
        // Some stored states allow no such place or direction.
        auto moved = *body;
        const bool turned = op.looks.empty() || detail::travel::look(moved, op.looks[i].yaw, op.looks[i].pitch);
        if (op.to) {
            const auto at = rest_point(*body, *op.to);
            // A frame or painting would have to leave the map it shows as well.
            if (op.level && body->hanging()) return refused(OperationFault::unsupported);
            if (op.level) {
                forget_gate(moved);
                detail::travel::enter_level(moved, *op.level);
            }
            if (moved.hanging()) moved.wall().object.cell = block_of(*op.to);
            place(moved, op.level ? *op.to : at);
        }
        if (!turned) return refused(OperationFault::unsupported);
        const CommandActorLevel arrival(ctx, op.level.value_or(level));
        if (const auto fault = admission(ctx, moved, level); fault != OperationFault::none) return refused(fault);
    }
    Plan plan{true, static_cast<std::int32_t>(op.targets.size()), {}, op.targets.size()};
    plan.apply = [&ctx, op, level] {
        // Entities that change their dimension get new ids.
        std::map<EntityId, EntityId> renamed;
        for (std::size_t i = 0; i < op.targets.size(); ++i) {
            const auto id = op.targets[i].id;
            const CommandActorLevel inside(ctx, level);
            if (op.level && !ctx.entity(id)) {
                // Its vehicle has taken it along. It stays seated and turns.
                const CommandActorLevel arrival(ctx, *op.level);
                const auto now = renamed.find(id);
                if (auto* rider = ctx.entity(now == renamed.end() ? id : now->second); rider && !op.looks.empty()) (void)detail::travel::look(*rider, op.looks[i].yaw, op.looks[i].pitch);
                continue;
            }
            if (!op.looks.empty()) turn_with_riders(ctx, id, op.looks[i], !op.to);
            if (!op.to) continue;
            if (op.level) {
                if (ctx.vehicle_of(id).value) detail::boats::leave_seat(ctx, id);
                forget_gate(*ctx.entity(id));
                for (const auto& [old, fresh] : ctx.transfer_entity(id, *op.level, *op.to)) renamed[old] = fresh;
                const CommandActorLevel arrival(ctx, *op.level);
                place(*ctx.entity(renamed.at(id)), *op.to);
                continue;
            }
            relocate(ctx, id, *op.to);
            if (auto* body = ctx.entity(id)) place(*body, body->position);
        }
    };
    return plan;
}
} // namespace circuit::gameplay::operation
