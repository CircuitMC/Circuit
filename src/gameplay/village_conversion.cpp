// SPDX-License-Identifier: AGPL-3.0-only
#include "village_life.hpp"
#include "village_trade.hpp"
#include "internal.hpp"
#include "leash.hpp"
#include "hostile.hpp"
#include "creeper_hit.hpp"
#include "block_ray.hpp"
#include "boat.hpp"
#include "player_spawn.hpp"
#include "team_rules.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail::village {
using namespace contracts;
namespace {
int recovery(RuleContext& ctx, Entity& body) {
    auto rng = own_random(body);
    int ticks = 1;
    if (rng.next_float() < .01f) {
        const auto p = block_of(body.position);
        int found{};
        for (int x = -4; x <= 4 && found < 14; ++x)
            for (int y = -4; y <= 4 && found < 14; ++y)
                for (int z = -4; z <= 4 && found < 14; ++z) {
                    const auto state = physics::registry_state_of(ctx.block({p.x+x, p.y+y, p.z+z}));
                    const auto block = state ? registry::block_of(*state) : std::nullopt;
                    if (!block) continue;
                    const auto name = registry::game_name(*block);
                    if (name != "iron_bars" && !name.ends_with("_bed")) continue;
                    ++found;
                    if (rng.next_float() < .3f) ++ticks;
                }
    }
    keep_random(body, rng);
    return ticks;
}

// Replacement transfers the profession and accumulated reputation. The
// new living body starts with its own health, arrival order and local clock.
Entity replace(const Entity& old, bool cure, LevelRandom& rng) {
    Entity child{cure ? EntityKind::villager : EntityKind::zombie_villager};
    child.position = old.position;
    child.velocity = old.velocity;
    if (old.animal_display().present() &&
        !child.set_animal_name(old.animal_name(), old.animal_name_visible()))
        throw std::logic_error("invalid converted villager name");
    auto& v = child.edit_resident();
    const auto& prior = old.resident();
    v.profile = prior.profile;
    v.gossips = prior.gossips;
    v.empty_offers = prior.empty_offers;
    const auto common = [](const auto& from, auto& to) {
        to.yaw = from.yaw;
        to.pitch = from.pitch;
        to.head_yaw = from.head_yaw;
        to.left_handed = from.left_handed;
        to.no_ai = from.no_ai;
        to.no_gravity = from.no_gravity;
        to.silent = from.silent;
        to.invulnerable = from.invulnerable;
        to.persistent = from.persistent;
    };
    LivingState effects;
    effects.effects = old.animal_effects();
    const double initial = rng.next_double();
    const double bonus = (initial - rng.next_double()) * .11485;
    if (cure) {
        common(old.zombie(), child.mob());
        child.mob().follow_bonus = bonus;
        child.mob().tags = old.projectile_tags();
        v.age = old.zombie().baby ? -24000 : 0;
        v.can_pick_up = true;
        gossip(v, prior.healer, GossipType::minor_positive, 25);
        gossip(v, prior.healer, GossipType::major_positive, 20);
        living::give(effects, gameplay::effects::id("nausea").value(), {0, 200});
    } else {
        common(old.mob(), child.zombie());
        if (!child.set_projectile_tags(old.mob().tags)) throw std::logic_error("infected tags");
        auto& z = child.zombie();
        z.baby = prior.age < 0;
        z.persistent = true;
        v.empty_gossips = v.gossips.empty();
        UndeadProfile gear;
        gear.follow_bonus = bonus;
        gear.knockback_bonus = rng.next_double() * .05;
        gear.reinforcements = rng.next_double() * .1;
        if (!z.loadout.set(std::move(gear))) throw std::logic_error("invalid infected profile");
    }
    if (!child.set_splash_effects(std::move(effects.effects))) throw std::logic_error("invalid converted effects");
    keep_random(child, rng);
    return child;
}

void convert(RuleContext& ctx, const Entity& original, bool cure) {
    const auto id = original.id;
    if (!cure && original.resident().sleeping) villager_bed(ctx, id, false);
    const Entity old = *ctx.peek_entity(id);
    const auto pos = block_of(old.position);
    const auto boat = ctx.vehicle_of(old.id);
    auto rng = own_random(old);
    auto child = replace(old, cure, rng);
    child.last_tick = ctx.now();
    leads::carry(old, child);
    const bool second_lead = cure && old.leash();
    const bool silent = cure ? old.zombie().silent : old.mob().silent;
    std::vector<ItemStack> drops;
    if (cure) {
        const auto& gear = old.zombie().loadout.get();
        for (std::size_t i = 0; i < gear.equipment.size(); ++i)
            if (!gear.equipment[i].empty() && gear.drop_chances[i] > 1.f) drops.push_back(gear.equipment[i]);
    } else if (ctx.bundle().protocol == 769) {
        auto profile = child.zombie().loadout.get();
        profile.drop_chances.fill(.085f);
        if (!child.zombie().loadout.set(std::move(profile))) throw std::logic_error("invalid infection drop chances");
    }
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1 + second_lead + static_cast<unsigned>(drops.size())) ||
        entity_payload_fault(child)) throw std::overflow_error("cannot reserve converted villager");
    leads::let_go(ctx, old);
    const auto fresh = ctx.spawn_entity(child);
    record_spawn(ctx, fresh, child);
    if (boat.value) {
        auto& seats = ctx.entity(boat)->vehicle_ride().edit().seats;
        for (auto& seat : seats) if (seat.creature == old.id) {
            ctx.bind_vehicle(old.id, {});
            seat.creature = fresh;
            ctx.bind_vehicle(fresh, boat);
            break;
        }
    }
    ctx.record(TraceKind::entity_removed, pos, old.id.value, static_cast<std::uint64_t>(RemovalReason::despawned));
    ctx.remove_entity(old.id);
    ctx.record(TraceKind::resident_conversion, pos, old.id.value, fresh.value,
               (cure ? 1U : 2U) | (silent ? 256U : 0U));
    if (cure)
        ctx.credit(old.resident().healer, {.trigger = "minecraft:cured_zombie_villager", .actors = {
            {.role = "zombie", .type = "minecraft:zombie_villager", .position = old.position, .baby = old.zombie().baby},
            {.role = "villager", .type = "minecraft:villager", .position = old.position, .baby = old.zombie().baby}}});
    for (const auto& stack : drops) pop_resource(ctx, pos, stack);
    if (second_lead) leads::duplicate(ctx, old.position);
}
} // namespace

bool cure(RuleContext& ctx, Entity& actor) {
    if (actor.kind != EntityKind::zombie_villager || !actor.zombie().health || actor.resident().curing < 0)
        return false;
    const int remaining = actor.resident().curing - recovery(ctx, actor);
    if (remaining > 0) {
        actor.edit_resident().curing = remaining;
        return false;
    }
    convert(ctx, actor, true);
    return true;
}

void attacked(Entity& victim, PlayerKey attacker) {
    if (victim.kind != EntityKind::villager) return;
    auto& v = victim.edit_resident();
    if (!victim.mob().no_ai) v.panic = 100;
    gossip(v, attacker, GossipType::minor_negative, 25);
}

std::optional<Vec3> hunt(RuleContext& ctx, Entity& source, double reach, float damage) {
    if (!source.zombie_family() || source.kind == EntityKind::zombified_piglin || source.zombie().no_ai ||
        source.zombie().activity.target != PlayerKey{} || source.zombie().health <= 0 ||
        ctx.vehicle_of(source.id).value) return {};
    auto& zombie = source.zombie();
    const auto box = entity_box(source);
    const auto feet = source.position;
    const Vec3 eye{feet.x, feet.y + zombie.eyes(), feet.z};
    const Entity* prey{};
    double best = reach * reach;
    for (const auto id : entities_intersecting(ctx, box.inflate(reach, 8., reach))) {
        const auto* other = ctx.peek_entity(id);
        if (!other || other->kind != EntityKind::villager || other->mob().health <= 0 ||
            team_rules::allied(ctx, source.uuid, other->uuid)) continue;
        const auto at = other->position;
        const double x = at.x - feet.x, y = at.y - feet.y, z = at.z - feet.z;
        const auto d = x*x + y*y + z*z;
        if (d > best || (prey && d == best && id > prey->id)) continue;
        const auto height = entity_eye_height(*other);
        if (!height || first_block(ctx, eye, {at.x, at.y + *height, at.z}, RayPurpose::item)) continue;
        best = d;
        prey = other;
    }
    if (!prey) return {};
    const auto goal = prey->position;
    zombie.aggressive = true;
    if (!box.inflate(.8, 0., .8).intersects(entity_box(*prey))) return goal;
    if (zombie.activity.attack_delay) return goal;
    zombie.activity.attack_delay = 20;
    const auto target = prey->id;
    const auto points = melee_strength(ctx, source, damage);
    const Entity attacker = source;
    if (!(points > 0) || !hit_hostile_mob(ctx, *prey, attacker, {}, goal, points)) return goal;
    auto* victim = ctx.entity(target);
    if (!victim || victim->kind != EntityKind::villager || victim->mob().health > 0.f) return goal;
    if (ctx.difficulty() == 3 || (ctx.difficulty() == 2 && ctx.random_float() < .5f))
        convert(ctx, *victim, false);
    return {};
}
} // namespace circuit::gameplay::detail::village
