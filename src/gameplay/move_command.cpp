// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "world_operation.hpp"

// `teleport` and `rotate` for entities that are not players.
namespace circuit::gameplay::operation {
using namespace contracts;
namespace {
// Kinds that keep a direction. Others are moved but not turned.
void turn(Entity& e, float yaw, float pitch) {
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
        if (!e.set_animal_traits(traits)) throw std::logic_error("invalid turned animal");
        e.animal().activity.yaw = yaw;
    }
}
} // namespace

Planned move(RuleContext& ctx, const MoveActors& op) {
    const auto level = op.targets.front().level;
    const CommandActorLevel scope(ctx, level);
    for (const auto& target : op.targets)
        if (!find_body(ctx, target)) return refused(OperationFault::missing);
    if (op.to && !ctx.chunk_generation(chunk_of(block_of(*op.to)))) return refused(OperationFault::unloaded);
    Plan plan{true, static_cast<std::int32_t>(op.targets.size()), {}, op.targets.size()};
    plan.apply = [&ctx, op, level] {
        const CommandActorLevel inside(ctx, level);
        for (std::size_t i = 0; i < op.targets.size(); ++i) {
            const auto id = op.targets[i].id;
            if (!op.looks.empty()) turn(*ctx.entity(id), op.looks[i].yaw, op.looks[i].pitch);
            if (!op.to) continue;
            if (ctx.vehicle_of(id).value) detail::boats::leave_seat(ctx, id);
            const auto from = chunk_of(block_of(ctx.peek_entity(id)->position)), next = chunk_of(block_of(*op.to));
            if (from != next)
                ctx.record(TraceKind::entity_changed_chunk, block_of(*op.to), id.value, pack_chunk(from), pack_chunk(next));
            ctx.relocate_entity(id, *op.to);
            // The fall ends here, and with it the vertical speed.
            auto& body = *ctx.entity(id);
            body.fall_distance = 0;
            body.velocity.y = 0;
            body.on_ground = true;
        }
    };
    return plan;
}
} // namespace circuit::gameplay::operation
