// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "wall_mount.hpp"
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
    if (body.hanging()) {
        // It hangs in the block that holds the point, facing as before.
        auto& object = body.wall().object;
        object.cell = block_of(to);
        to = object.center(body.kind == EntityKind::painting);
    }
    body.position = to;
    // The fall ends here, and with it the vertical speed.
    body.fall_distance = 0;
    body.velocity.y = 0;
    body.on_ground = true;
    if (body.exhibition()) body.exhibit().object.flags |= Exhibit::grounded;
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
        if (op.to) place(moved, *op.to);
        if (!turned || entity_payload_fault(moved) || !moved.supports_hanging(ctx.bundle()) ||
            !moved.supports_exhibit(ctx.bundle())) return refused(OperationFault::unsupported);
    }
    if (op.to && !ctx.chunk_generation(chunk_of(block_of(*op.to)))) return refused(OperationFault::unloaded);
    Plan plan{true, static_cast<std::int32_t>(op.targets.size()), {}, op.targets.size()};
    plan.apply = [&ctx, op, level] {
        const CommandActorLevel inside(ctx, level);
        for (std::size_t i = 0; i < op.targets.size(); ++i) {
            const auto id = op.targets[i].id;
            if (!op.looks.empty()) (void)turn(*ctx.entity(id), op.looks[i].yaw, op.looks[i].pitch);
            if (!op.to) continue;
            if (ctx.vehicle_of(id).value) detail::boats::leave_seat(ctx, id);
            const bool framed = ctx.peek_entity(id)->hanging();
            if (framed) detail::walls::removed(ctx, id); // off the map it shows
            const auto from = chunk_of(block_of(ctx.peek_entity(id)->position)), next = chunk_of(block_of(*op.to));
            if (from != next)
                ctx.record(TraceKind::entity_changed_chunk, block_of(*op.to), id.value, pack_chunk(from), pack_chunk(next));
            ctx.relocate_entity(id, *op.to);
            place(*ctx.entity(id), *op.to);
        }
    };
    return plan;
}
} // namespace circuit::gameplay::operation
