// SPDX-License-Identifier: AGPL-3.0-only
#include "guided.hpp"
#include "projectile_contact.hpp"
#include <circuit/contracts/contact_position.hpp>
#include "entity_bearing.hpp"
#include "internal.hpp"
#include <circuit/gameplay/actor_action.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail::guided {
using namespace contracts;

namespace {
std::optional<Vec3> locate(RuleContext& ctx, PlayerKey key) {
    if (key == PlayerKey{}) return {};
    if (const auto present = ctx.presence_of(key)) {
        const auto* user = ctx.peek_player(key);
        if (!user || !user->avatar || user->avatar->living.dead || present->spectator ||
            user->avatar->dimension != ctx.dimension() || user->avatar->awaiting_credits) return {};
        auto p = present->position;
        p.y = (p.y + player::body(p, ctx.player_pose(key)).max_y) * .5;
        return p;
    }
    const auto* body = ctx.find_leash_holder({key.hi, key.lo});
    if (!body || dying_actor(*body) || body->returns || body->kind == EntityKind::boat) return {};
    auto p = body->position;
    p.y = (p.y + entity_box(*body).max_y) * .5;
    return p;
}

bool open(RuleContext& ctx, BlockPos p) {
    return within_border(p) && ctx.world().contains_y(p.y) && ctx.chunk_generation(chunk_of(p)) &&
           ctx.block(p).is_air();
}

int axis(Direction d) { return static_cast<unsigned>(d) / 2; }

Vec3 unit(Vec3 v, double scale) {
    const auto length = std::sqrt(v.x*v.x + v.y*v.y + v.z*v.z);
    if (!(length > 1.e-7)) return {};
    return {v.x / length * scale, v.y / length * scale, v.z / length * scale};
}

// Prefer a free axis that reduces the remaining distance. Close to
// the target the final leg can follow it directly. Never request a new
// column to plan a turn.
void route(RuleContext& ctx, Entity& e, Vec3 at, Vec3 target, int avoid) {
    auto r = own_random(e);
    auto& g = e.fireball().guidance.edit();
    const auto here = block_of(at);
    const auto goal = block_of(target);
    g.direction = 6;
    Vec3 toward{target.x - at.x, target.y - at.y, target.z - at.z};
    if (toward.x*toward.x + toward.y*toward.y + toward.z*toward.z > 4.) {
        std::array<Direction, 6> preferred{}, fallback{};
        int count{}, total{};
        for (auto d : all_directions) {
            const auto p = here.relative(d);
            if (!open(ctx, p)) continue;
            fallback[total++] = d;
            if (axis(d) == avoid) continue;
            const auto h = offset(d);
            if ((goal.x - here.x) * h.dx + (goal.y - here.y) * h.dy + (goal.z - here.z) * h.dz > 0)
                preferred[count++] = d;
        }
        if (count || total) {
            const auto d = count ? preferred[r.next_int(count)] : fallback[r.next_int(total)];
            g.direction = std::to_underlying(d);
            const auto step = offset(d);
            toward = {double(step.dx), double(step.dy), double(step.dz)};
        }
    }
    g.delta = unit(toward, .15);
    g.steps = 10 + r.next_int(5) * 10;
    keep_random(e, r);
}
} // namespace

void advance(RuleContext& ctx, Entity& e) {
    auto& shot = e.fireball();
    auto& g = shot.guidance.edit();
    auto& v = e.velocity;
    if (locate(ctx, g.target)) {
        const auto turn = [](double& speed, double& delta) {
            delta = std::clamp(delta * 1.025, -1., 1.);
            speed += (delta - speed) * .2;
        };
        turn(v.x, g.delta.x);
        turn(v.y, g.delta.y);
        turn(v.z, g.delta.z);
    } else {
        g.target = {};
        if (!shot.no_gravity) v.y -= .04;
    }
    if (v == Vec3{}) return;
    const float yaw = arrow_angle(v.x, v.z) + 90.f;
    const float pitch = arrow_angle(v.y, std::hypot(v.x, v.z)) - 90.f;
    shot.yaw = std::fmod(shot.yaw, 360.f);
    while (yaw - shot.yaw < -180.f) shot.yaw -= 360.f;
    while (yaw - shot.yaw >= 180.f) shot.yaw += 360.f;
    shot.yaw += (yaw - shot.yaw) * .5f;
    shot.pitch += (pitch - shot.pitch) * .5f;
}

void redirect(RuleContext& ctx, Entity& e, Vec3 next) {
    auto& g = e.fireball().guidance.edit();
    const auto goal = locate(ctx, g.target);
    if (!goal) return;
    bool change = g.steps > 0 && --g.steps == 0;
    if (g.direction < 6) {
        const auto d = static_cast<Direction>(g.direction);
        const auto cell = block_of(next), target = block_of(*goal);
        change |= !open(ctx, cell.relative(d)) || (axis(d) == 0 ? cell.y == target.y :
                   axis(d) == 1 ? cell.z == target.z : cell.x == target.x);
    }
    if (change) route(ctx, e, next, *goal, g.direction / 2);
}

bool shoot(RuleContext& ctx, const Entity& shooter, Vec3 origin, Vec3 destination, PlayerKey target, bool blue) {
    const bool skull = shooter.kind == EntityKind::wither;
    if ((!skull && shooter.kind != EntityKind::shulker) || shooter.uuid == entity::Uuid{} ||
        !within_border(origin) || !ctx.world().contains_position_y(origin.y) ||
        !ctx.chunk_generation(chunk_of(block_of(origin))) || !ctx.final_ids() || !ctx.can_spawn_linked(1)) return false;
    Entity e{skull ? EntityKind::wither_skull : EntityKind::shulker_bullet};
    e.last_tick = ctx.now();
    e.seeded = true;
    e.own_random = shooter.own_random;
    e.position = origin;
    auto& f = e.fireball();
    f.owner = shooter.uuid;
    f.fire = ctx.bundle().protocol == 769 ? -1 : 0;
    if (skull) {
        e.velocity = unit({destination.x - origin.x, destination.y - origin.y, destination.z - origin.z}, .1);
        if (e.velocity == Vec3{}) return false;
        f.power = blue ? 1 : 0;
        f.yaw = shooter.mob().yaw;
        f.pitch = shooter.mob().pitch;
        if (!shooter.mob().silent) ctx.record(TraceKind::level_event, block_of(shooter.position), 1024);
    } else {
        f.guidance.edit().target = target;
        const auto& shell = std::get<ShulkerData>(shooter.mob().equipped().profile.data);
        route(ctx, e, origin, destination, shell.face / 2);
    }
    const auto id = ctx.spawn_entity(e);
    record_spawn(ctx, id, *ctx.peek_entity(id));
    return true;
}

bool intercept(RuleContext& ctx, EntityId id, bool hand, bool strong) {
    const auto* target = ctx.peek_entity(id);
    if (!target || target->kind != EntityKind::shulker_bullet) return false;
    const auto p = target->position;
    ctx.record(TraceKind::bullet_broken, block_of(p), id.value, strong,
               contact_position::encode(1 + target->fireball().silent + 2 * hand, p));
    projectile::remove(ctx, id, p, RemovalReason::despawned);
    return true;
}

void affect(LivingState& life, bool skull, int difficulty) {
    if (!skull) living::give(life, effects::id("levitation").value(), {0, 200});
    else if (difficulty >= 2) living::give(life, effects::id("wither").value(), {1, difficulty == 3 ? 800 : 200});
}

void reward(RuleContext& ctx, EntityId shooter) {
    auto* actor = shooter.value ? ctx.entity(shooter) : nullptr;
    if (!actor || actor->kind != EntityKind::wither || !actor->mob().health) return;
    actor->mob().health = std::min(300.f, actor->mob().health + 5.f);
}

void struck(RuleContext& ctx, const Entity& source, EntityId victim, EntityId shooter) {
    const bool skull = source.kind == EntityKind::wither_skull;
    auto* body = ctx.entity(victim);
    if (!body || dying_actor(*body)) {
        if (skull) reward(ctx, shooter);
        return;
    }
    if (body->kind == EntityKind::wither || (skull && body->kind == EntityKind::wither_skeleton)) return;
    LivingState state;
    state.effects = body->animal_effects();
    affect(state, skull, ctx.difficulty());
    if (state.effects != body->animal_effects() && !body->set_splash_effects(std::move(state.effects)))
        throw std::logic_error("invalid projectile effect");
}
} // namespace circuit::gameplay::detail::guided
