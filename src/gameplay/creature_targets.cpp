// SPDX-License-Identifier: AGPL-3.0-only
#include "creature_targets.hpp"
#include "attack_pace.hpp"
#include "block_ray.hpp"
#include "cow_breeding.hpp"
#include "internal.hpp"
#include "marine.hpp"
#include "team_rules.hpp"
#include "village_life.hpp"
#include <circuit/gameplay/effects.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/living.hpp>

namespace circuit::gameplay::detail::targets {
namespace {
using contracts::PlayerKey;
using contracts::Vec3;

bool keeps(const Entity& e) { return e.undead_family() || e.kind == EntityKind::endermite; }
HostileActivity& activity(Entity& e) { return e.undead_family() ? e.undead().activity : e.endermite().activity; }

// Kinds attacked without a wound, among the 29 recorded. Snow golems were
// attacked too, but they throw at monsters: whether anybody goes for one
// that has thrown nothing is not settled.
bool wanted(const Entity& hunter, const Entity& other) {
    using enum EntityKind;
    if (hunter.kind == zombified_piglin || hunter.kind == endermite) return false;
    if (other.kind == iron_golem) return true;
    const bool hatchling = other.kind == turtle && other.on_ground && young_equipped(other);
    if (hunter.skeleton_family())
        return hunter.kind == wither_skeleton && (other.kind == piglin || hatchling);
    return other.kind == villager || other.kind == wandering_trader || hatchling ||
           (hunter.kind == drowned && other.kind == axolotl);
}

double square(Vec3 a, Vec3 b) {
    const double x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

void forget(Entity& e) {
    auto& a = activity(e);
    a.victim = {};
    a.unseen = a.search_delay = a.waypoint = 0;
    lower_weapon(e);
}

// A wither skeleton withers creatures on both servers. On 1.21.8 a cow led
// away after a blow lost a point every 40 ticks, four times, which fits the
// 200 ticks a player gets. Effects of the other kinds were not looked at.
void afflict(RuleContext& ctx, EntityId id) {
    auto* e = ctx.entity(id);
    if (!e || !animal::accepts_arrow(*e) || e->kind == EntityKind::wither_skeleton) return;
    static const auto wither = effects::id("wither").value();
    LivingState list;
    list.effects = e->animal_effects();
    if (living::give(list, wither, {0, 200})) (void)e->set_animal_effects(std::move(list.effects));
}

void strike(RuleContext& ctx, Entity& source, const Entity& prey, float base) {
    activity(source).attack_delay = attack_interval(source.kind);
    ctx.record(source.kind == EntityKind::endermite ? TraceKind::endermite_attack : TraceKind::hostile_attack,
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

void provoke(Entity& victim, const Entity& source) {
    if (!keeps(victim)) return;
    // A drowned hurt in the name of another did not answer.
    if (source.kind == EntityKind::drowned && victim.kind == EntityKind::drowned) return;
    entity::Uuid culprit{};
    if (source.kind == EntityKind::arrow) {
        if (source.arrow().shot) culprit = source.arrow().shot->mob_owner();
    } else if (source.kind == EntityKind::trident) culprit = source.trident().mob_owner;
    else if (source.kind == EntityKind::snowball) culprit = source.snowball().caster;
    else if (source.leash_body()) culprit = source.uuid;
    if (culprit == entity::Uuid{} || culprit == victim.uuid) return;
    if (victim.undead_family() ? victim.undead().no_ai || !(victim.undead().health > 0)
                               : victim.endermite().traits.no_ai || !(victim.endermite().health > 0)) return;
    auto& a = activity(victim);
    if (a.victim == culprit) return;
    a.target = {};
    a.victim = culprit;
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
        if (source.kind == EntityKind::zombified_piglin || source.kind == EntityKind::endermite ||
            (source.skeleton_family() && (source.id.value + source.tick_count) % 5)) return {};
        for (const auto id : entities_intersecting(ctx, entity_box(source).inflate(profile.follow, 8., profile.follow))) {
            const auto* other = ctx.peek_entity(id);
            if (!fit(other) || !wanted(source, *other)) continue;
            if (prey) {
                const auto d = square(other->position, feet), best = square(prey->position, feet);
                if (d > best || (d == best && other->id > prey->id)) continue;
            }
            if (visible(*other)) prey = other;
        }
        if (!prey) return {};
        a.victim = prey->uuid;
        seen = true;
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
    if (aim_weapon(ctx, source, goal, box.max_y - box.min_y)) return goal;
    if (!a.attack_delay && entity_box(source).inflate(melee_reach_padding, 0, melee_reach_padding).intersects(box))
        strike(ctx, source, *prey, profile.attack);
    return goal;
}

} // namespace circuit::gameplay::detail::targets
