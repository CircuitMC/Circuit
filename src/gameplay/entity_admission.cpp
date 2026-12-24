// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "entity_travel.hpp"
#include "entity_turn.hpp"
#include "mount.hpp"
#include "world_operation.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/entity_host.hpp>
#include <circuit/gameplay/entity_loader.hpp>
#include <limits>

// One admission for every entity that a command creates or moves. It asks
// what a checkpoint and a restored world ask, before anything is changed.
namespace circuit::gameplay::operation {
using namespace contracts;

OperationFault admission(RuleContext& ctx, const Entity& future) {
    if (!within_border(future.position) || !ctx.chunk_generation(chunk_of(block_of(future.position))))
        return OperationFault::unloaded;
    auto body = future;
    // A birth has no identity yet.
    if (!body.id.value) {
        if (body.uuid == entity::Uuid{}) body.uuid = {1, 1};
        body.assign_spawn_id({1});
    }
    const HostScope scope{ctx.bundle(), ctx.dimension(), ctx.now(), std::numeric_limits<std::uint64_t>::max()};
    bool column{};
    if (!detail::active_in_level(body, ctx.bundle().rules->id, ctx.dimension(), true) ||
        saved_fault(body, scope, column) || body.fall_distance > fall_limit) return OperationFault::unsupported;
    if ((body.kind == EntityKind::minecart || body.kind == EntityKind::boat) && body.vehicle_load() &&
        body.vehicle_load()->loot && !can_open_vehicle(ctx.data(), body.vehicle_load()->loot)) return OperationFault::unsupported;
    return OperationFault::none;
}

OperationFault admission(RuleContext& ctx, std::span<const LoadedEntity> party) {
    for (std::size_t i = 0; i < party.size(); ++i) {
        const auto& body = party[i].body;
        if (const auto fault = admission(ctx, body); fault != OperationFault::none) return fault;
        if (!ctx.can_refer(body)) return OperationFault::unsupported;
        if (!i) continue;
        // Seats are taken in the order of the data. What rides carries
        // nobody itself.
        const auto hull = party[i].vehicle;
        std::size_t before{};
        for (std::size_t j = 1; j < i; ++j) before += party[j].vehicle == hull;
        const auto& carrier = party[hull].body;
        const bool fits = !hull && (carrier.is_vehicle() ? detail::boats::seats_another(carrier, body, before) :
            !before && detail::mounts::valid_jockey(carrier, body) && detail::mounts::adult(carrier));
        if (!fits) return OperationFault::unsupported;
    }
    return OperationFault::none;
}

OperationFault admission(RuleContext& ctx, const Entity& lead, DimensionId from) {
    if (const auto fault = admission(ctx, lead); fault != OperationFault::none) return fault;
    if (lead.kind == EntityKind::item) return OperationFault::none;
    for (const auto id : detail::travel::riders(lead)) {
        Entity rider;
        {
            const CommandActorLevel source(ctx, from);
            const auto* e = ctx.peek_entity(id);
            if (!e) return OperationFault::unsupported;
            rider = *e;
        }
        if (from != ctx.dimension()) detail::travel::enter_level(rider, ctx.dimension());
        detail::travel::ride_along(lead, rider, 0);
        if (const auto fault = admission(ctx, rider); fault != OperationFault::none) return fault;
    }
    return OperationFault::none;
}
} // namespace circuit::gameplay::operation
