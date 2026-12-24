// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "entity_travel.hpp"
#include "world_operation.hpp"

// `teleport` and `rotate` for entities that are not players.
namespace circuit::gameplay::operation {
using namespace contracts;
namespace {
// Kinds that keep a direction. Others are moved but not turned.
bool turn(Entity& e, float yaw, float pitch) {
    const auto body = [&](auto& m) {
        m.yaw = m.head_yaw = yaw;
        m.pitch = pitch;
    };
    if (e.has_ground_body()) body(e.hostile_mob());
    else if (e.fish_family()) body(e.fish());
    else if (e.undead_family()) body(e.undead());
    else if (e.kind == EntityKind::endermite) body(e.endermite());
    else if (e.kind == EntityKind::item) e.item().rotation = {yaw, pitch};
    else if (animal_species(e.kind)) {
        auto traits = e.animal_traits();
        traits.yaw = yaw;
        traits.pitch = pitch;
        // A walking animal keeps the same direction in its movement state.
        if (e.animal().activity.walking()) e.animal().activity.yaw = traits.steering_yaw();
        return e.set_animal_traits(traits);
    }
    return true;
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
        const bool turned = op.looks.empty() || turn(moved, op.looks[i].yaw, op.looks[i].pitch);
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
        const CommandActorLevel inside(ctx, level);
        for (std::size_t i = 0; i < op.targets.size(); ++i) {
            const auto id = op.targets[i].id;
            if (!op.looks.empty()) (void)turn(*ctx.entity(id), op.looks[i].yaw, op.looks[i].pitch);
            if (!op.to) continue;
            if (op.level) {
                if (!ctx.entity(id)) continue;
                if (ctx.vehicle_of(id).value) detail::boats::leave_seat(ctx, id);
                forget_gate(*ctx.entity(id));
                ctx.transfer_entity(id, *op.level, *op.to);
                const CommandActorLevel arrival(ctx, *op.level);
                place(*ctx.entity(id), *op.to);
                continue;
            }
            relocate(ctx, id, *op.to);
            if (auto* body = ctx.entity(id)) place(*body, body->position);
        }
    };
    return plan;
}
} // namespace circuit::gameplay::operation
