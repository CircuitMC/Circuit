// SPDX-License-Identifier: AGPL-3.0-only
#include "nether_mobs.hpp"
#include "raiders.hpp"
#include "cow_breeding.hpp"
#include "marine.hpp"
#include "attack_pace.hpp"
#include "team_rules.hpp"
#include "enderman_attention.hpp"
#include "hostile.hpp"
#include "ground_walk.hpp"
#include "slime.hpp"
#include "block_ray.hpp"
#include "creeper_hit.hpp"
#include "endermite.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "zombie.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail {
namespace {

bool candidate(const Entity& hunter, const Entity& target) {
    if (hunter.id == target.id || target.uuid == entity::Uuid{}) return false;
    if (raid_actor(hunter.kind)) return raiders::prey(hunter, target);
    if (hunter.kind == EntityKind::iron_golem && raid_actor(target.kind)) return target.mob().health > 0.f;
    if (nether::fighter(hunter.kind)) return nether::prey(hunter, target);
    if (hunter.kind == EntityKind::iron_golem && nether::fighter(target.kind)) return target.mob().health > 0;
    // The one that hurt it, whatever kind it is.
    if (hunter.mob().victim == target.uuid && (hunter.kind == EntityKind::silverfish || hunter.kind == EntityKind::blaze ||
        hunter.kind == EntityKind::witch || hunter.kind == EntityKind::enderman)) return animal::accepts_arrow(target);
    if (hunter.kind == EntityKind::enderman)
        return target.kind == EntityKind::endermite ? target.endermite().health > 0 :
               hunter.mob().victim == target.uuid && target.kind == EntityKind::iron_golem && target.mob().health > 0;
    if (hunter.kind == EntityKind::ghast || hunter.kind == EntityKind::cat) return false;
    if (hunter.kind == EntityKind::silverfish || hunter.kind == EntityKind::blaze ||
        hunter.kind == EntityKind::witch || hunter.kind == EntityKind::breeze || hunter.slime_family())
        return target.kind == EntityKind::iron_golem && target.mob().health > 0;
    if (target.undead_family()) return target.undead().health > 0;
    if (target.kind == EntityKind::endermite) return target.endermite().health > 0;
    if (target.spider_family() || target.slime_family() || target.kind == EntityKind::silverfish ||
        target.kind == EntityKind::enderman || target.kind == EntityKind::warden ||
        target.kind == EntityKind::witch || target.kind == EntityKind::breeze || target.fire_mob())
        return target.hostile_mob().health > 0;
    return false;
}

void strike(RuleContext& ctx, Entity& source, const Entity& other, float base) {
    const bool guard = source.kind == EntityKind::iron_golem;
    const auto origin = contracts::block_of(source.position);
    const auto attack = nether::fighter(source.kind) ? nether::attack(source.kind) :
                        raid_actor(source.kind) ? raiders::swing(source) :
                        guard ? TraceKind::iron_golem_attack :
                        source.kind == EntityKind::blaze ? TraceKind::blaze_attack :
                        source.kind == EntityKind::enderman ? TraceKind::enderman_attack : TraceKind::silverfish_attack;
    const auto damage = melee_strength(ctx, source, base);
    source.mob().activity.attack_delay = attack_interval(source.kind,
        nether::boar(source.kind) && source.mob().equipped().profile.young());
    ctx.record(attack, origin, source.id.value);
    if (!(damage > 0)) return;
    // The source and location must survive a lethal hit adding drops.
    const Entity actor = source;
    if (raid_actor(source.kind))
        raiders::hit(ctx, actor, other, damage);
    else if (nether::boar(source.kind))
        nether::strike_creature(ctx, actor, other, damage);
    else if (other.undead_family())
        (void)hit_zombie(ctx, other, actor, {}, other.position, damage);
    else if (other.kind == EntityKind::endermite)
        (void)hit_endermite(ctx, other, actor, {}, other.position, damage);
    else
        (void)marine::bite(ctx, actor, other, damage);
}

} // namespace

std::optional<contracts::Vec3> hunt_ground_mob(RuleContext& ctx, Entity& source, HostileProfile profile) {
    auto& m = source.mob();
    auto& a = m.activity;
    if (m.no_ai || a.target != contracts::PlayerKey{}) return {};
    const bool guard = source.kind == EntityKind::iron_golem;
    const bool looking = m.victim == entity::Uuid{};
    if (looking) {
        // A silverfish only retaliates against another creature. A golem
        // looks for nearby monsters, independently of player hostility.
        if (!guard && !nether::fighter(source.kind) && !raid_actor(source.kind) && !source.slime_family() && source.kind != EntityKind::enderman &&
            source.kind != EntityKind::breeze) return {};
        auto random = own_random(source);
        const auto scan = random.next_int(5) == 0;
        keep_random(source, random);
        if (!scan) return {};
    }

    const auto feet = source.position;
    const auto box = entity_box(source);
    const contracts::Vec3 eyes{feet.x, feet.y + profile.eyes, feet.z};
    const Entity* closest{};
    double limit = profile.follow * profile.follow;
    for (const auto id : entities_intersecting(ctx, box.inflate(profile.follow, 8., profile.follow))) {
        const auto* other = ctx.peek_entity(id);
        if (!other || (!looking && other->uuid != m.victim) || !candidate(source, *other)) continue;
        if ((nether::fighter(source.kind) || raid_actor(source.kind)) && team_rules::allied(ctx, source.uuid, other->uuid)) continue;
        const auto p = other->position;
        const double x = p.x - feet.x, y = p.y - feet.y, z = p.z - feet.z;
        const auto square = x * x + y * y + z * z;
        if (square > limit || (closest && square == limit && closest->id < id)) continue;
        const auto height = entity_eye_height(*other);
        if (!height || ((source.kind != EntityKind::vex || looking) &&
            first_block(ctx, eyes, {p.x, p.y + *height, p.z}, RayPurpose::item))) continue;
        closest = other;
        limit = square;
    }
    if (!closest) {
        if (!looking) cancel_roam(source);
        m.victim = {};
        if (source.kind == EntityKind::enderman) enderman::disengage(m);
        return {};
    }
    const auto goal = closest->position;
    m.victim = closest->uuid;
    if (looking && nether::pig(source.kind)) nether::hunt(source, *closest);
    if (source.kind == EntityKind::enderman) m.enderman.aggressive = true;
    const double dx = goal.x - feet.x, dz = goal.z - feet.z;
    m.head_yaw = arrow_angle(dx, dz) - 90.f;
    const auto dy = goal.y + *entity_eye_height(*closest) - eyes.y;
    m.pitch = std::clamp(-arrow_angle(std::hypot(dx, dz), dy), -30.f, 30.f);
    if (source.kind == EntityKind::witch || source.kind == EntityKind::breeze) return goal;
    if (raid_actor(source.kind)) {
        const auto bounds = entity_box(*closest);
        const bool hold = raiders::stand(source, std::sqrt(limit));
        if (raiders::ranged(ctx, source, goal, bounds.max_y - bounds.min_y))
            return hold ? std::nullopt : std::optional{goal};
    }
    if (source.kind == EntityKind::piglin) {
        const auto bounds = entity_box(*closest);
        if (nether::crossbow(ctx, source, goal, bounds.max_y - bounds.min_y))
            return limit > 49. ? std::optional{goal} : std::nullopt;
    }
    const double reach = source.kind == EntityKind::vex ? 0. : melee_reach_padding;
    if (!box.inflate(reach, 0, reach).intersects(entity_box(*closest))) return goal;
    if (source.slime_family()) {
        // The recipient's protection window controls repeated contacts.
        // Do not start a normal twenty-tick swing cooldown on a slime.
        const auto base = slime_damage(source);
        if (!base) return {};
        const auto amount = melee_strength(ctx, source, static_cast<float>(base));
        const auto id = source.id;
        if (amount > 0.f && hit_hostile_mob(ctx, *closest, source, {}, goal, amount))
            slime_sound(ctx, *ctx.entity(id), contracts::slime_sound::Action::attack, feet);
        return {};
    }
    if (!a.attack_delay) strike(ctx, source, *closest, profile.attack);
    return {};
}

} // namespace circuit::gameplay::detail
