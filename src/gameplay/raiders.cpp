// SPDX-License-Identifier: AGPL-3.0-only
#include "raiders.hpp"
#include "patrol_captain.hpp"
#include "raid.hpp"
#include "village_range.hpp"
#include <cmath>
#include "spells.hpp"
#include "cow_breeding.hpp"
#include "internal.hpp"
#include "creeper_hit.hpp"
#include "entity_bearing.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::raiders {
using namespace contracts;

bool rally(RuleContext& ctx, Entity& e, GroundWalker walker, Vec3& speed) {
    const auto* raid = raids::joined(ctx, e);
    if (!raid || !raid->active || raid->status == RaidStatus::stopped) return false;
    auto& m = e.mob();
    if (raid->status == RaidStatus::loss) {
        cancel_roam(e);
        if (raider(e.kind) && !m.no_ai) {
            m.edit_equipped().celebration = 20;
            auto random = own_random(e);
            if (e.on_ground && random.next_int(50) == 0) speed.y = .42f;
            keep_random(e, random);
        }
        return true;
    }
    const auto start = block_of(e.position);
    if (!e.ground_roam() && e.on_ground) {
        auto goal = raid->center;
        auto gap = [&](BlockPos p) { return std::hypot(double(p.x)-start.x, double(p.z)-start.z); };
        if (gap(goal) <= 16.) {
            if ((e.tick_count + e.id.value) % 20) return true;
            auto sites = village::occupied(ctx, start, 48);
            if (sites.empty()) return false;
            auto random = own_random(e);
            goal = sites[random.next_int(static_cast<int>(sites.size()))];
            keep_random(e, random);
            if (gap(goal) < 2.) return false;
        }
        const auto d = std::min(1., 10./gap(goal));
        goal = {start.x + int(std::round((goal.x-start.x)*d)), start.y,
                start.z + int(std::round((goal.z-start.z)*d))};
        if (!within_border(goal) || !ctx.chunk_generation(chunk_of(goal))) return false;
        if (const auto y = ctx.column_top(goal.x, goal.z); y && std::abs(*y + 1-start.y) < 6) goal.y = *y+1;
        if (!e.set_ground_roam(GroundRoam{goal, e.tick_count})) return false;
    }
    if (e.ground_roam()) roam_ground(ctx,e,walker,m.yaw,m.head_yaw,speed);
    return true;
}

bool march(RuleContext& ctx, Entity& e, GroundWalker walker, Vec3& speed) {
    if (e.kind == EntityKind::witch) return rally(ctx,e,walker,speed);

    const auto& old = std::get<RaiderData>(e.mob().equipped().profile.data);
    if (old.raid) return rally(ctx,e,walker,speed);
    if (!old.patrolling || !old.patrol) return false;
    auto& m = e.mob();
    walker.speed *= old.leader ? .595f : .7f;
    if (!e.ground_roam() && e.on_ground) {
        const auto at = block_of(e.position);
        auto goal = *old.patrol;
        const auto dist = [&](BlockPos p) { return std::hypot(double(p.x)-at.x, double(p.z)-at.z); };
        const auto leader = old.leader;
        bool group{};
        for (auto id : ctx.entities_in_cells({at.x-16,at.y-16,at.z-16}, {at.x+16,at.y+16,at.z+16})) {
            if (id == e.id) continue;
            const auto* other = ctx.peek_entity(id);
            if (!other || !raider(other->kind) || other->mob().health <= 0.f) continue;
            const auto& partner = std::get<RaiderData>(other->mob().equipped().profile.data);
            if (!partner.patrolling || partner.raid) continue;
            group = true;
            if (!leader && partner.leader) {
                const auto ahead = block_of(other->position);
                if (dist(ahead) > 6.) goal = ahead;
                else if (partner.patrol) goal = *partner.patrol;
                break;
            }
        }
        if (!group) {
            std::get<RaiderData>(m.edit_equipped().profile.data).patrolling = false;
            return false;
        }
        if (leader && dist(goal) < 10.) {
            auto random = own_random(e);
            goal = patrol_goal(at, random);
            keep_random(e, random);
            std::get<RaiderData>(m.edit_equipped().profile.data).patrol = goal;
        }
        const auto scale = std::min(1., 10. / std::max(1., dist(goal)));
        goal = {at.x + static_cast<int>(std::round((goal.x-at.x)*scale)), at.y,
                at.z + static_cast<int>(std::round((goal.z-at.z)*scale))};
        if (goal == at || !within_border(goal) || !ctx.chunk_generation(chunk_of(goal))) return false;
        if (const auto top = ctx.column_top(goal.x, goal.z); top && std::abs(*top + 1 - at.y) <= 4)
            goal.y = *top + 1;
        if (!e.set_ground_roam(GroundRoam{goal, e.tick_count})) return false;
    }
    if (e.ground_roam()) roam_ground(ctx, e, walker, m.yaw, m.head_yaw, speed);
    return true;
}

bool armed(const Entity& actor) {
    if (actor.kind != EntityKind::pillager) return true;
    const auto& hands = actor.mob().equipped().profile.gear;
    return hands[0].item == items::crossbow || hands[1].item == items::crossbow;
}

bool prey(const Entity& actor, const Entity& other) {
    if (!armed(actor) || !animal::accepts_arrow(other) || raid_actor(other.kind) ||
        other.kind == EntityKind::witch || other.kind == EntityKind::armor_stand) return false;
    if (actor.kind == EntityKind::vindicator &&
        std::get<RaiderData>(actor.mob().equipped().profile.data).johnny) return true;
    if (other.kind == EntityKind::villager) return other.resident().age >= 0;
    if (other.kind == EntityKind::iron_golem || other.kind == EntityKind::wandering_trader) return true;
    return other.uuid != entity::Uuid{} && actor.mob().victim == other.uuid;
}

bool occupied(const Entity& actor) {
    if (!raider(actor.kind)) return false;
    const auto& role = std::get<RaiderData>(actor.mob().equipped().profile.data);
    return role.stun || role.roar || role.spell;
}

bool stand(const Entity& actor, double distance) {
    if (occupied(actor)) return true;
    if (actor.kind == EntityKind::evoker) return distance < 12.;
    if (actor.kind == EntityKind::pillager)
        return actor.mob().equipped().sight >= 5 && distance <= 8.;
    if (actor.kind == EntityKind::illusioner)
        return actor.mob().equipped().sight >= 20 && distance <= 15.;
    return false;
}

// Owner links survive rekeys and suspension. Adopt an available
// summoner's focus, never a stale numeric runtime id.
void follow(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    if (m.no_ai || m.victim != entity::Uuid{} || m.activity.target != PlayerKey{}) return;
    const auto owner = std::get<VexData>(m.equipped().profile.data).owner;
    if (owner == PlayerKey{}) return;
    const auto* caster = ctx.find_leash_holder({owner.hi, owner.lo});
    if (!caster || !caster->uses_mob_payload() || caster->id == actor.id || !caster->mob().health) return;
    m.activity.target = caster->mob().activity.target;
    if (m.activity.target == PlayerKey{}) m.victim = caster->mob().victim;
}

void fly(RuleContext& ctx, Entity& actor, std::optional<Vec3> target, Vec3& speed) {
    const auto pos = actor.position;
    auto& m = actor.mob();
    auto& state = m.edit_equipped();
    if (const auto id = m.activity.target; id != PlayerKey{}) {
        if (const auto player = ctx.presence_of(id)) {
            target = player->position;
            target->y += gameplay::player::body({}, ctx.player_pose(id)).max_y * .9;
        }
    } else if (target) target->y += 1.;
    if (!target || m.activity.attack_delay) state.charging = false;
    auto random = own_random(actor);
    if (target && !state.charging && !m.activity.attack_delay && random.next_int(7) == 0) {
        state.charging = true;
        if (!m.silent) ctx.record(TraceKind::vex_charge, block_of(pos), actor.id.value);
    }
    if (!state.charging) {
        target.reset();
        const auto anchor = std::get<VexData>(state.profile.data).bound.value_or(block_of(pos));
        if (random.next_int(7) == 0)
            target = Vec3{anchor.x + random.next_int(15) - 6.5, anchor.y + .5 + random.next_int(11) - 5.,
                          anchor.z + random.next_int(15) - 6.5};
    }
    keep_random(actor, random);
    if (!target) return;
    const auto x = target->x - pos.x, y = target->y - pos.y, z = target->z - pos.z;
    const auto distance = std::hypot(x, y, z);
    if (distance < .5) {
        speed = {speed.x * .5, speed.y * .5, speed.z * .5};
        return;
    }
    const auto impulse = (state.charging ? .05 : .0125) / distance;
    speed.x += x * impulse;
    speed.y += y * impulse;
    speed.z += z * impulse;
    m.yaw = m.head_yaw = arrow_angle(x, z) - 90.f;
}

TraceKind swing(Entity& actor) {
    if (actor.kind == EntityKind::vex) actor.mob().edit_equipped().charging = false;
    if (actor.kind == EntityKind::ravager) {
        std::get<RaiderData>(actor.mob().edit_equipped().profile.data).attack = 10;
        return TraceKind::ravager_attack;
    }
    return actor.kind == EntityKind::vex ? TraceKind::vex_attack : TraceKind::vindicator_attack;
}

void lost_target(Entity& actor) {
    if (actor.kind == EntityKind::vex) actor.mob().edit_equipped().charging = false;
    if (actor.kind != EntityKind::pillager && actor.kind != EntityKind::illusioner) return;
    auto& state = actor.mob().edit_equipped();
    state.charge = state.sight = state.shot_delay = 0;
    state.charging = false;
}

// A roar is audible at the end of the stun, ten turns before its
// contact pulse. The latter reaches the corners of an inflated box.
Vec3 toss(Vec3 origin, Vec3 target) {
    const double x = target.x - origin.x, z = target.z - origin.z;
    const auto scale = 4. / std::max(.1, x * x + z * z);
    return {x * scale, .2, z * scale};
}

void roar(RuleContext& ctx, const Entity& actor) {
    const Entity beast = actor;
    const auto range = entity_box(beast).inflate(4., 4., 4.);
    for (auto id : entities_intersecting(ctx, range)) {
        const auto* other = ctx.peek_entity(id);
        if (!other || other->kind == EntityKind::ravager || other->kind == EntityKind::armor_stand ||
            !animal::accepts_arrow(*other) || !range.intersects(entity_box(*other))) continue;
        const auto push = toss(beast.position, other->position);
        if (!raider(other->kind)) hit(ctx, beast, *other, 6.f);
        // Even a resistant target, an illager or a target still in its
        // hurt window receives the independent pressure impulse.
        auto* body = ctx.entity(id);
        if (!body) continue;
        auto& v = body->velocity;
        const Vec3 next{v.x + push.x, v.y + push.y, v.z + push.z};
        if (valid_velocity(next)) v = next;
    }
    std::vector<PlayerKey> victims;
    for (const auto& player : ctx.presences()) {
        if (player.spectator) continue;
        if (range.intersects(gameplay::player::body(player.position, ctx.player_pose(player.player))))
            victims.push_back(player.player);
    }
    for (auto player : victims) wave(ctx, beast, player);
}

bool block(RuleContext& ctx, Entity& beast) {
    auto& role = std::get<RaiderData>(beast.mob().edit_equipped().profile.data);
    if (role.stun || role.roar) return false;
    auto random = own_random(beast);
    const bool stun = random.next_int(2) == 0;
    keep_random(beast, random);
    if (!stun) return false;
    role.stun = 40;
    ctx.record(TraceKind::ravager_stunned, block_of(beast.position), beast.id.value, beast.mob().silent);
    return true;
}

void advance(RuleContext& ctx, Entity& actor) {
    auto& state = actor.mob().edit_equipped();
    if (actor.kind == EntityKind::vex) {
        actor.mob().no_gravity = true;
        follow(ctx, actor);
        auto& life = std::get<VexData>(state.profile.data).life;
        if (life && *life <= 1) {
            *life = 20;
            namespace cue = animal_arrow_event;
            expose_hostile_mob(ctx, actor.id, TraceKind::animal_environment_hurt, 1.f,
                               cue::environment_flags(cue::Environment::starve));
        } else if (life) --*life;
        return;
    }
    auto& role = std::get<RaiderData>(state.profile.data);
    if (role.attack) --role.attack;
    if (role.roar && --role.roar == 10) {
        roar(ctx, actor);
        return;
    }
    if (role.stun && !--role.stun) {
        role.roar = 20;
        if (!actor.mob().silent) ctx.record(TraceKind::ravager_roar, block_of(actor.position), actor.id.value);
    }
    spells::tick(ctx, actor);
}
} // namespace circuit::gameplay::detail::raiders
