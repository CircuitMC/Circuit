// SPDX-License-Identifier: AGPL-3.0-only
#include "mount.hpp"
#include "block_ray.hpp"
#include "entity_bearing.hpp"
#include "fireball_actor.hpp"
#include "internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>
#include <cmath>

namespace circuit::gameplay::detail::mounts {
using namespace contracts;
namespace {
struct Victim {
    Vec3 feet{};
    double height{};
};

std::optional<Victim> attacker(RuleContext& ctx, const Entity& body, entity::Uuid uuid) {
    const auto found = fireball_actor(ctx, uuid, body.position);
    if (found.player != PlayerKey{}) {
        const auto* inv = ctx.peek_player(found.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->awaiting_credits ||
            !survival_like(inv->avatar->game_mode) || !ctx.difficulty()) return {};
        const auto p = inv->avatar->position;
        return Victim{p, player::body(p, ctx.player_pose(found.player)).max_y - p.y};
    }
    if (!found.mob.value || found.mob == body.id) return {};
    const auto* e = ctx.peek_entity(found.mob);
    if (!e || e->returns || e->uuid != uuid) return {};
    const auto box = entity_box(*e);
    return Victim{e->position, box.max_y - box.min_y};
}

void reset(EquipmentState& a) {
    a.spit_target = {};
    a.spit_delay = 0;
}
} // namespace

void retaliate(Entity& body, entity::Uuid culprit) {
    if (!llama_kind(body.kind) || body.mob().no_ai || !body.mob().health ||
        culprit == entity::Uuid{} || culprit == body.uuid) return;
    auto& a = body.mob().edit_equipped();
    if (a.spit_target == culprit) return;
    a.spit_target = culprit;
    a.spit_delay = 41;
}

// One response per provocation. Keep the target by UUID so unloading a
// chunk cannot redirect the shot to an unrelated local entity id.
std::optional<Vec3> spit(RuleContext& ctx, Entity& body) {
    auto& mob = body.mob();
    auto& a = mob.edit_equipped();
    if (!a.spit_delay) return {};
    const auto target = attacker(ctx, body, a.spit_target);
    if (!target || a.riders[0] != PlayerKey{} || ctx.vehicle_of(body.id).value) {
        reset(a);
        return {};
    }
    const auto origin = body.position;
    const auto dx = target->feet.x - origin.x, dz = target->feet.z - origin.z;
    const auto distance = std::hypot(dx, dz);
    if (distance > 32. || std::abs(target->feet.y - origin.y) > 16.) {
        reset(a);
        return {};
    }
    const auto size = ground_body(body);
    const auto eyes = Vec3{origin.x, origin.y + size.eyes, origin.z};
    const auto point = Vec3{target->feet.x, target->feet.y + target->height / 3., target->feet.z};
    mob.head_yaw = mob.yaw = arrow_angle(dx, dz) - 90.f;
    const bool ready = a.spit_delay == 1;
    if (!ready) --a.spit_delay;
    if (distance > 20. || first_block(ctx, eyes, point, RayPurpose::item)) return target->feet;
    if (!ready || !ctx.final_ids() || !ctx.can_spawn_linked(1)) return origin;

    // Measured horizontal offset is 0.95 blocks for an adult and
    // scales with the young animal's width. Motion starts at eye level.
    const double offset = (.5 + size.width * .5) / std::max(distance, .0001);
    const Vec3 muzzle{origin.x + dx * offset, eyes.y - .1, origin.z + dz * offset};
    if (!within_border(muzzle) || !ctx.world().contains_position_y(muzzle.y) ||
        !ctx.chunk_generation(chunk_of(block_of(muzzle)))) return origin;
    const double x = point.x - muzzle.x, z = point.z - muzzle.z;
    const double y = point.y - muzzle.y + .2 * std::hypot(x, z);
    const auto length = std::hypot(x, y, z);
    if (length < .0001) return origin;
    auto random = own_random(body);
    LevelRandom launch(random.next_long());
    const auto component = [&](double v) {
        const auto first = launch.next_double();
        return 1.5 * (v / length + (first - launch.next_double()) * .0172275 * 10.);
    };
    Entity shot{EntityKind::llama_spit};
    shot.position = muzzle;
    shot.last_tick = ctx.now();
    shot.velocity = {component(x), component(y), component(z)};
    auto& state = shot.fireball();
    state.owner = body.uuid;
    state.yaw = arrow_angle(shot.velocity.z, shot.velocity.x);
    state.pitch = arrow_angle(std::hypot(shot.velocity.x, shot.velocity.z), shot.velocity.y);
    keep_random(shot, launch);
    const auto owner = body.id;
    const auto silent = mob.silent;
    const auto first = random.next_float();
    const auto pitch = 1.f + (first - random.next_float()) * .2f;
    keep_random(body, random);
    reset(a);
    if (!silent) projectile_sound(ctx, TraceKind::llama_spit, owner, origin, pitch);
    const auto id = ctx.spawn_entity(shot);
    record_spawn(ctx, id, shot);
    return origin;
}
} // namespace circuit::gameplay::detail::mounts
