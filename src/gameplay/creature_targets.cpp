// SPDX-License-Identifier: AGPL-3.0-only
#include "creature_targets.hpp"
#include "attack_pace.hpp"
#include "block_ray.hpp"
#include "body_candidates.hpp"
#include "cow_breeding.hpp"
#include "enderman_attention.hpp"
#include "ground_walk.hpp"
#include "internal.hpp"
#include "marine.hpp"
#include "nether_mobs.hpp"
#include "raiders.hpp"
#include "team_rules.hpp"
#include "wither_rose.hpp"
#include "village_life.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/living.hpp>

namespace circuit::gameplay::detail::targets {
namespace {
using contracts::PlayerKey;
using contracts::Vec3;

// The kinds without a target in a record of their own.
bool keeps(const Entity& e) {
    return e.undead_family() || e.spider_family() || e.kind == EntityKind::creeper || e.kind == EntityKind::endermite;
}
HostileActivity& activity(Entity& e) {
    return e.undead_family() ? e.undead().activity :
           e.kind == EntityKind::endermite ? e.endermite().activity : e.hostile_mob().activity;
}

// The body behind a wound, or nothing once it is gone.
const Entity* culprit(RuleContext& ctx, const Entity& source) {
    if (source.kind == EntityKind::arrow)
        return source.arrow().shot ? ctx.find_leash_holder(source.arrow().shot->mob_owner()) : nullptr;
    if (source.kind == EntityKind::trident) return ctx.find_leash_holder(source.trident().mob_owner);
    if (source.kind == EntityKind::snowball) return ctx.find_leash_holder(source.snowball().caster);
    return source.leash_body() ? &source : nullptr;
}

// Whether a wound in the name of the other turns this kind on it, as recorded
// on both servers with ten other kinds. Not recorded: brutes, which answer
// everybody, evokers, illusioners and ravagers, which follow vindicators,
// magma cubes, which follow slimes, and the kinds at the end, which answer
// the creatures with a target of their own as before. The spikes of a
// guardian are no answer of this sort.
bool answers(const Entity& victim, const Entity& foe) {
    using enum EntityKind;
    if (keeps(victim)) return victim.kind != drowned || foe.kind != drowned;
    if (!victim.uses_mob_payload() || victim.kind == villager || victim.kind == warden || victim.kind == cat ||
        peaceful_equipped(victim.kind)) return false;
    if (raid_actor(victim.kind)) return !raid_actor(foe.kind) && foe.kind != witch;
    switch (victim.kind) {
    case blaze: case hoglin: case piglin: return foe.kind != victim.kind;
    case witch: return foe.kind != witch && foe.kind != zombie && foe.kind != skeleton && foe.kind != spider;
    case slime: case magma_cube: return foe.kind == iron_golem;
    case phantom: case guardian: return false;
    case silverfish: case enderman: case piglin_brute: return true;
    default: return foe.uses_mob_payload();
    }
}

// Those that stayed with the player they were after when a cow hurt them.
bool loyal(EntityKind kind) {
    return kind == EntityKind::piglin || kind == EntityKind::vindicator || kind == EntityKind::creeper;
}

// Kinds attacked without a wound, among the 29 recorded. Snow golems were
// attacked too, but they throw at monsters: whether anybody goes for one
// that has thrown nothing is not settled. Spiders went for iron golems at
// night in every recorded course (nav_shapes, nav_water).
bool wanted(const Entity& hunter, const Entity& other) {
    using enum EntityKind;
    if (hunter.kind == spider) return other.kind == iron_golem;
    if (!hunter.undead_family() || hunter.kind == zombified_piglin) return false;
    if (other.kind == iron_golem) return true;
    const bool hatchling = other.kind == turtle && other.on_ground && young_equipped(other);
    if (hunter.skeleton_family())
        return hunter.kind == wither_skeleton && (other.kind == piglin || hatchling);
    return other.kind == villager || other.kind == wandering_trader || hatchling ||
           (hunter.kind == drowned && other.kind == axolotl);
}

// What it finds without seeing it. Husks that stood behind glass went for the
// villager as soon as the glass was gone, though it was nine to thirteen
// blocks below by then (nav_drops); others walked up to closed doors (nav_doors).
bool notices(const Entity& hunter, const Entity& other) {
    using enum EntityKind;
    return (hunter.kind == zombie || hunter.kind == husk) && (other.kind == villager || other.kind == wandering_trader);
}

double square(Vec3 a, Vec3 b) {
    const double x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

void forget(Entity& e) {
    auto& a = activity(e);
    a.victim = {};
    a.unseen = a.search_delay = a.waypoint = 0;
    cancel_roam(e); // the way led to it
    lower_weapon(e);
}

// A wither skeleton withers creatures on both servers. On 1.21.8 a cow led
// away after a blow lost a point every 40 ticks, four times, which fits the
// 200 ticks a player gets. Effects of the other kinds were not looked at.
void afflict(RuleContext& ctx, EntityId id) {
    auto* e = ctx.entity(id);
    if (!e || !animal::accepts_arrow(*e) || !roses::withers(e->kind)) return;
    static const auto wither = effects::id("wither").value();
    LivingState list;
    list.effects = e->animal_effects();
    if (living::give(list, wither, {0, 200})) (void)e->set_splash_effects(std::move(list.effects));
}

void strike(RuleContext& ctx, Entity& source, const Entity& prey, float base) {
    activity(source).attack_delay = attack_interval(source.kind);
    ctx.record(source.kind == EntityKind::endermite ? TraceKind::endermite_attack :
               source.spider_family() ? TraceKind::spider_attack : TraceKind::hostile_attack,
               contracts::block_of(source.position), source.id.value);
    const auto points = melee_strength(ctx, source, base);
    if (!(points > 0)) return;
    // The hit may append drops and move both bodies.
    const Entity attacker = source;
    const auto id = prey.id;
    if (!marine::bite(ctx, attacker, prey, points)) return;
    if (attacker.kind == EntityKind::wither_skeleton) afflict(ctx, id);
    if (attacker.zombie_family() && attacker.kind != EntityKind::zombified_piglin) village::infect(ctx, id);
}
} // namespace

void provoke(RuleContext& ctx, Entity& victim, const Entity& source) {
    const auto* foe = culprit(ctx, source);
    if (!foe || foe->uuid == entity::Uuid{} || foe->uuid == victim.uuid || !answers(victim, *foe)) return;
    if (victim.uses_mob_payload()) {
        auto& m = victim.mob();
        if (m.no_ai || !(m.health > 0) || (loyal(victim.kind) && m.activity.target != PlayerKey{})) return;
        if (victim.kind == EntityKind::enderman) {
            enderman::disengage(m);
            m.enderman.aggressive = true;
        }
        if (nether::pig(victim.kind)) nether::hunt(victim, *foe);
        m.victim = foe->uuid;
        m.activity.target = {};
        m.activity.unseen = m.activity.search_delay = m.activity.waypoint = 0;
        return;
    }
    const bool idle = victim.undead_family() ? victim.undead().no_ai || !(victim.undead().health > 0) :
        victim.kind == EntityKind::endermite ? victim.endermite().traits.no_ai || !(victim.endermite().health > 0) :
                                               victim.hostile_mob().no_ai || !(victim.hostile_mob().health > 0);
    auto& a = activity(victim);
    if (idle || a.victim == foe->uuid || (loyal(victim.kind) && a.target != PlayerKey{})) return;
    a.target = {};
    a.victim = foe->uuid;
    a.unseen = a.search_delay = a.waypoint = 0;
}

std::optional<Vec3> hunt(RuleContext& ctx, Entity& source, const HostileProfile& profile) {
    auto& a = activity(source);
    if (profile.no_ai || a.target != PlayerKey{}) return {};
    if (!source.skeleton_family() && ctx.vehicle_of(source.id).value) {
        if (a.victim != entity::Uuid{}) forget(source);
        return {};
    }
    const auto feet = source.position;
    const Vec3 eye{feet.x, feet.y + profile.eyes, feet.z};
    const double reach = profile.follow * profile.follow;
    const auto fit = [&](const Entity* e) {
        return e && e->id != source.id && e->uuid != entity::Uuid{} && animal::accepts_arrow(*e) &&
               square(e->position, feet) <= reach && !team_rules::allied(ctx, source.uuid, e->uuid);
    };
    const auto visible = [&](const Entity& e) {
        const auto height = entity_eye_height(e);
        return height && !first_block(ctx, eye, {e.position.x, e.position.y + *height, e.position.z}, RayPurpose::item);
    };
    const Entity* prey{};
    bool seen{};
    if (a.victim != entity::Uuid{}) {
        prey = ctx.find_leash_holder(a.victim);
        if (!fit(prey)) prey = nullptr;
        seen = prey && visible(*prey);
        // Sixty ticks without sight are those recorded for a player. Skeletons
        // seemed to keep a creature behind a wall for about 300.
        if (!seen && (!prey || a.unseen == 60)) {
            forget(source);
            prey = nullptr;
        }
    }
    if (!prey) {
        // Archers look every fifth tick, which is a choice to save work: the
        // first arrow of a skeleton hit a golem 25 and 30 ticks after both
        // appeared, and the draw takes 20 of them.
        if (source.kind == EntityKind::spider ? spider_bright(ctx, source).value_or(true) || (source.id.value + source.tick_count) % 5 :
            !source.undead_family() || source.kind == EntityKind::zombified_piglin ||
            (source.skeleton_family() && (source.id.value + source.tick_count) % 5)) return {};
        // Every species accepted by wanted uses the ordinary cell bounds.
        const auto sought = [&](const Entity& e) { return wanted(source, e); };
        for (const auto id : fixed_bodies_intersecting(ctx, entity_box(source).inflate(profile.follow, 8., profile.follow), std::cref(sought))) {
            const auto* other = ctx.peek_entity(id);
            if (!fit(other)) continue;
            if (prey) {
                const auto d = square(other->position, feet), best = square(prey->position, feet);
                if (d > best || (d == best && other->id > prey->id)) continue;
            }
            if (notices(source, *other) || visible(*other)) prey = other;
        }
        if (!prey) return {};
        a.victim = prey->uuid;
        seen = visible(*prey);
    }
    const auto goal = prey->position;
    if (!seen) {
        ++a.unseen;
        lose_aim(source);
        return goal;
    }
    a.unseen = 0;
    face(source, eye, {goal.x, goal.y + *entity_eye_height(*prey), goal.z});
    const auto box = entity_box(*prey);
    // A creeper counts down in place of a blow.
    if (source.kind == EntityKind::creeper) return goal;
    if (aim_weapon(ctx, source, goal, box.max_y - box.min_y)) return goal;
    if (!a.attack_delay && entity_box(source).inflate(melee_reach_padding, 0, melee_reach_padding).intersects(box))
        strike(ctx, source, *prey, profile.attack);
    return goal;
}

} // namespace circuit::gameplay::detail::targets
