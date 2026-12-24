// SPDX-License-Identifier: AGPL-3.0-only
#include "enderman.hpp"
#include "internal.hpp"
#include "sensor.hpp"
#include "monster_habitat.hpp"
#include <circuit/contracts/contact_position.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::enderman {

std::optional<Vec3> destination(RuleContext& ctx, Vec3 probe) {
    const auto world = ctx.world();
    if (!contracts::within_border(probe) || !world.contains_position_y(probe.y)) return {};
    auto cell = contracts::block_of(probe);
    if (!ctx.chunk_generation(contracts::chunk_of(cell))) return {};
    const auto& size = *ground_mob_profile(EntityKind::enderman);
    while (cell.y > world.min_y) {
        --cell.y;
        const auto state = ctx.block(cell);
        if (state.is_unloaded()) return {};
        if (is_solid(state)) {
            if (holds_water_fluid(state)) return {};
            const auto box = physics::box_at(probe, size.width, size.height);
            if (!spawning::spawn_space(ctx, box, false)) return {};
            return probe;
        }
        probe.y -= 1.;
    }
    return {};
}

namespace {
std::optional<Vec3> choose(RuleContext& ctx, Vec3 feet, LevelRandom& random, std::optional<Vec3> toward) {
    const auto world = ctx.world();
    Vec3 point;
    if (toward) {
        const auto dx = toward->x - feet.x;
        const auto dy = toward->y - feet.y;
        const auto dz = toward->z - feet.z;
        const auto length = std::hypot(dx, dy, dz);
        if (!(length > 0)) return {};
        point = {feet.x + (random.next_double() - .5) * 8 + dx * 16 / length,
                 feet.y + random.next_int(16) - 8 + dy * 16 / length,
                 feet.z + (random.next_double() - .5) * 8 + dz * 16 / length};
    } else {
        point = {feet.x + (random.next_double() - .5) * 64, feet.y + random.next_int(64) - 32,
                 feet.z + (random.next_double() - .5) * 64};
    }
    point.y = std::clamp(point.y, static_cast<double>(world.min_y),
                         static_cast<double>(world.min_y + world.height - 1));
    return destination(ctx, point);
}

bool relocate(RuleContext& ctx, EntityId id, std::optional<Vec3> toward, unsigned attempts) {
    auto* actor = ctx.entity(id);
    if (!actor || actor->kind != EntityKind::enderman || !actor->mob().health) return false;
    if (ctx.vehicle_of(id).value) return false;
    auto random = own_random(*actor);
    const auto feet = actor->position;
    const auto silent = actor->mob().silent;
    std::optional<Vec3> next;
    while (attempts-- && !next) next = choose(ctx, feet, random, toward);
    keep_random(*actor, random);
    if (!next) return false;
    const auto from = contracts::block_of(feet);
    const auto to = contracts::block_of(*next);
    actor->mob().activity.waypoint = 0;
    actor->fall_distance = 0;
    (void)actor->set_ground_roam({});
    if (contracts::chunk_of(from) != contracts::chunk_of(to))
        ctx.record(TraceKind::entity_changed_chunk, to, id.value, contracts::pack_chunk(contracts::chunk_of(from)),
                   contracts::pack_chunk(contracts::chunk_of(to)));
    const auto owner = actor->uuid;
    ctx.relocate_entity(id, *next);
    ctx.record(TraceKind::enderman_teleport, from, id.value, silent, contracts::contact_position::encode(1, feet));
    ctx.record(TraceKind::enderman_teleport, to, id.value, silent, contracts::contact_position::encode(2, *next));
    vibration::offer(ctx, {vibration::Event::teleport, feet, owner});
    return true;
}
} // namespace

bool teleport(RuleContext& ctx, EntityId id, std::optional<Vec3> toward) {
    return relocate(ctx, id, toward, 1);
}

Dodge projectile(RuleContext& ctx, EntityId id) {
    const auto* actor = ctx.peek_entity(id);
    if (!actor || actor->kind != EntityKind::enderman) return Dodge::ordinary;
    if (!actor->mob().health || actor->mob().invulnerable) return Dodge::stopped;
    // A projectile passes through a seated one, which stays where it is.
    if (ctx.vehicle_of(id).value) return Dodge::escaped;
    return relocate(ctx, id, {}, 64) ? Dodge::escaped : Dodge::stopped;
}

} // namespace circuit::gameplay::detail::enderman
