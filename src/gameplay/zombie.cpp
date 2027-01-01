// SPDX-License-Identifier: AGPL-3.0-only
#include "animal_attacker.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ruin_resident.hpp>
#include "zombie.hpp"
#include "village_command.hpp"
#include "village_life.hpp"
#include "creature_targets.hpp"
#include "zombie_combat.hpp"
#include "zombie_loot.hpp"
#include "animal_environment.hpp"
#include "animal_impact.hpp"
#include <circuit/gameplay/animal_motion.hpp>
#include "fall.hpp"
#include "hostile.hpp"
#include "internal.hpp"
#include "leash.hpp"
#include "precipitation.hpp"
#include "regional_difficulty.hpp"
#include "item_wear.hpp"
#include "plate_internal.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/contracts/cauldron_contact.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::gameplay::animal {
void check_cauldron(RuleContext&, EntityId, contracts::Vec3 opening);
}

namespace circuit::gameplay::detail {
namespace {

void convert_undead(RuleContext& ctx, const Entity& old) {
    const bool skeleton = old.kind == EntityKind::skeleton;
    const bool husk = old.kind == EntityKind::husk;
    const bool leashed = old.leash() != nullptr;
    if (!ctx.final_ids() || !ctx.can_spawn_linked(leashed ? 2 : 1))
        throw std::overflow_error("cannot reserve a converted identity");

    // This is a new creature. Carry the pose, equipment and visible
    // injury over without transferring damage immunity or the AI target.
    const auto old_id = old.id;
    const auto cell = contracts::block_of(old.position);
    const auto& source = old.undead();
    const bool burning = source.activity.arrow_fire != 0;
    Entity body{skeleton ? EntityKind::stray : husk ? EntityKind::zombie : EntityKind::drowned};
    if (!old.animal_effects().empty() && !body.set_splash_effects(old.animal_effects()))
        throw std::logic_error("invalid converted effects");
    // Replacements carry names, forced visibility and immunity.
    // The explicit Glowing tag disappears on conversion.
    if (old.animal_display().present() && !body.set_animal_name(old.animal_name(), old.animal_name_visible()))
        throw std::logic_error("invalid converted name");
    if (skeleton) body.on_ground = old.on_ground;
    body.position = old.position;
    body.velocity = old.velocity;
    body.last_tick = ctx.now();
    auto& z = body.undead();
    if (!skeleton) {
        body.zombie().baby = old.zombie().baby;
        body.zombie().can_break_doors = old.zombie().can_break_doors;
    }
    z.persistent = source.persistent;
    z.loadout.set_tags(source.loadout.tags());
    z.silent = source.silent;
    z.invulnerable = source.invulnerable;
    z.left_handed = source.left_handed;
    z.no_gravity = source.no_gravity;
    z.can_pick_up_loot = source.can_pick_up_loot;
    z.yaw = source.yaw;
    z.pitch = source.pitch;
    z.head_yaw = source.head_yaw;
    z.restored_hurt = source.hurt_time ? source.hurt_time : source.restored_hurt;

    const auto& gear = source.loadout.get();
    UndeadProfile profile;
    if (ctx.bundle().protocol == 769) profile.drop_chances.fill(.085f);
    for (std::size_t i = 0; i < gear.equipment.size(); ++i) {
        if (gear.equipment[i].empty()) continue;
        profile.equipment[i] = gear.equipment[i];
        profile.drop_chances[i] = gear.drop_chances[i];
    }
    LevelRandom child(own_random(old).next_long());
    if (!skeleton) {
        profile.knockback_bonus = child.next_double() * .05;
        profile.reinforcements = child.next_double() * .1;
    }
    if (!z.loadout.set(std::move(profile))) throw std::logic_error("invalid converted equipment");
    keep_random(body, child);

    leads::carry(old, body);
    leads::let_go(ctx, old);
    // Appending the replacement can invalidate the old entity reference.
    const auto fresh = ctx.spawn_entity(body);
    record_spawn(ctx, fresh, body);
    ctx.record(TraceKind::entity_removed, cell, old_id.value, static_cast<std::uint64_t>(RemovalReason::despawned), 0);
    ctx.remove_entity(old_id);
    const auto kind = skeleton ? TraceKind::skeleton_conversion :
                      husk ? TraceKind::husk_conversion : TraceKind::drowned_conversion;
    ctx.record(kind, cell, old_id.value, fresh.value, burning);
    if (leashed) leads::duplicate(ctx, body.position);
}

void daylight(RuleContext& ctx, Entity& body) {
    if (body.kind == EntityKind::zombified_piglin || body.kind == EntityKind::wither_skeleton) return;
    if (ctx.dimension() != contracts::DimensionId::overworld) return;
    auto& z = body.undead();
    const auto sky = ctx.sky();
    if (sky.darken >= 4 && (!sky.raining || !z.activity.arrow_fire)) return;
    const auto feet = body.position;
    const auto eyes = body.skeleton_family() ? 1.74f : body.zombie().eyes();
    const auto pos = contracts::block_of({feet.x, feet.y + eyes, feet.z});
    if (pos.y < ctx.world().min_y || (ctx.world().contains_y(pos.y) && ctx.sky_light(pos) < 15)) return;
    if (sky.raining && climate::rain_at(ctx, pos)) {
        z.activity.arrow_fire = 0;
        return;
    }
    if (body.kind == EntityKind::husk || sky.darken >= 4 || body.frozen_ticks ||
        water_at(ctx, entity_box(body)).inside) return;
    // Clear midday exposures in both releases ignite for 160 ticks.
    // The trial and the head slot's wear use Circuit's saved private
    // stream, independent of combat loot and the world's level draws.
    auto random = own_random(body);
    const auto exposed = random.next_float() < .04f;
    if (exposed) {
        const auto& head = z.loadout.get().equipment.back();
        if (!head.empty()) {
            if (item_wear::limit(head) > 0 && random.next_int(2)) {
                auto profile = z.loadout.get();
                if (item_wear::one(profile.equipment.back()) && !z.loadout.set(std::move(profile)))
                    throw std::logic_error("invalid undead head wear");
            }
        } else {
            if (!z.activity.arrow_fire)
                ctx.record(TraceKind::cauldron_contact, contracts::block_of(feet), body.id.value, 0,
                           contracts::cauldron_event::payload(contracts::cauldron_event::Action::creature_ignited, feet));
            z.activity.arrow_fire = std::max<std::uint16_t>(160, z.activity.arrow_fire);
            animal::note_ignition(body);
        }
    }
    keep_random(body, random);
}

void tick_undead_effects(RuleContext& ctx, EntityId id) {
    const auto& e = *ctx.peek_entity(id);
    auto effects = e.animal_effects();
    if (effects.empty()) return;
    for (auto it = effects.begin(); it != effects.end();) {
        // A fatal pulse can add drops and move entity storage. Apply
        // the dose against the opening list and reacquire the next body.
        auto& actor = *ctx.entity(id);
        const auto& level = it->levels.front();
        const auto age = level.duration == effects::infinite
            ? static_cast<std::int32_t>(actor.tick_count % 0x7fffffff) : level.duration;
        if (actor.undead().health && effects::acts(it->id, age, level.amplifier)) {
            const auto scale = 1U << std::min(3, level.amplifier);
            if (it->id == 5)
                expose_zombie(ctx, id, TraceKind::animal_magic_hurt, 6.f * scale,
                              contracts::animal_arrow_event::instant_damage);
            else if (it->id == 6) {
                auto& hp = actor.undead().health;
                hp = std::min(contracts::skeleton_max_health(skeleton_species(actor.kind)), hp + 4.f * scale);
            } else if (it->id == 19 && actor.kind != EntityKind::wither_skeleton)
                expose_zombie(ctx, id, TraceKind::animal_magic_hurt, 1.f, contracts::animal_arrow_event::wither);
        }
        if (effects::tick(*it).ended) it = effects.erase(it);
        else ++it;
    }
    if (!ctx.entity(id)->set_splash_effects(std::move(effects))) throw std::logic_error("invalid undead effect tick");
}

void land(RuleContext& ctx, EntityId id, double distance) {
    const auto& body = *ctx.peek_entity(id);
    if (!body.undead().health || water_at(ctx, entity_box(body)).inside) return;
    const bool last = ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    const auto safe = AnimalMotionEffects::read(body.animal_effects()).safe_fall_distance();
    const auto points = fall_points(static_cast<float>(distance), safe, last);
    if (points > 0) expose_zombie(ctx, id, TraceKind::animal_fall_hurt, static_cast<float>(points), 0);
}

} // namespace

bool submerged_drowned(RuleContext& ctx, const Entity& body) {
    return body.kind == EntityKind::drowned && water_at(ctx, entity_box(body)).inside;
}

void expose_zombie(RuleContext& ctx, EntityId id, TraceKind type, float points, std::uint32_t source) {
    auto& active = *ctx.entity(id);
    const auto& before = active.undead();
    if (!before.health || (before.protected_hit() && points <= before.activity.last_hit)) return;
    auto body = active;
    const bool fall = type == TraceKind::animal_fall_hurt;
    using namespace contracts::animal_arrow_event;
    const auto cause = environment(source);
    const bool armored = type == TraceKind::animal_lava_hurt ||
        (type == TraceKind::animal_environment_hurt && cause != Environment::drown &&
         cause != Environment::in_wall && cause != Environment::freeze && cause != Environment::generic);
    const auto defense = contact_defense(ctx.data(), body, type, source);
    if (!wound_zombie(body, points, armored, false, false, false, defense)) return;
    const auto& z = body.undead();
    std::optional<CreatureDrops> drops;
    if (!z.health && ctx.game_rule("doMobLoot")) {
        drops = preview_creature_drops(ctx, body, before.player_credit != 0);
        if (!drops || !drops->can_emit(ctx))
            throw std::overflow_error("cannot reserve zombie death drops");
    }
    const auto prior = contracts::encode_hostile_health(before.health);
    if (!fall) arrow_sound_origin(ctx, body, body.position, {points, before.health, z.health, before.protected_hit()}, source);
    apply_undead_wound(active, body);
    const bool young = body.zombie_family() && body.zombie().baby;
    auto after = contracts::encode_hostile_health(z.health);
    if (fall) {
        const auto level = resistance_level(body);
        const bool piglin = body.kind == EntityKind::zombified_piglin;
        const bool drowned = body.kind == EntityKind::drowned;
        const bool wet = submerged_drowned(ctx, body);
        const auto species = skeleton_species(body.kind);
        if (body.kind == EntityKind::zombie_villager) {
            after = contracts::encode_ground_fall(contracts::GroundSpecies::zombie_villager, z.health, z.silent,
                                                   level < 4 ? 0 : static_cast<std::uint8_t>(level));
        } else if (body.kind == EntityKind::husk || body.kind == EntityKind::wither_skeleton) {
            after = contracts::encode_variant_fall(z.health, body.kind == EntityKind::wither_skeleton, young,
                                                  level < 4 ? 0 : static_cast<std::uint8_t>(level));
        } else if (level < 4) {
            after = contracts::encode_hostile_fall(z.health, young, drowned, wet, species, piglin);
        } else {
            const auto amplifier = static_cast<std::uint8_t>(level);
            after = piglin ? contracts::encode_resisted_piglin_fall(z.health, young, amplifier)
                           : contracts::encode_resisted_undead_fall(z.health, young, drowned, wet, species, amplifier);
        }
        if (z.silent && body.kind != EntityKind::zombie_villager) after |= contracts::hostile_undead_silent;
    }
    ctx.record(type, contracts::block_of(body.position), id.value, after, prior);
    if (!z.health) finish_creature_death(ctx, body, body.position, drops ? &*drops : nullptr);
}

namespace {
void prepare_loadout(Entity& body, LevelRandom random, const contracts::VersionBundle& bundle, bool hard) {
    if (body.skeleton_family()) {
        // All 144 no-NBT releases carried a main-hand bow. Explicit
        // equipment bypasses this preparation, including an empty hand.
        auto& archer = body.skeleton();
        UndeadProfile p;
        const auto first = random.next_double();
        p.follow_bonus = (first - random.next_double()) * .11485;
        archer.left_handed = random.next_float() < .05f;
        p.equipment[0] = {body.kind == EntityKind::wither_skeleton ? items::stone_sword : items::bow, 1};
        if (bundle.protocol == 772) p.drop_chances[0] = .085f;
        if (!archer.loadout.set(std::move(p))) throw std::logic_error("invalid prepared archer");
        keep_random(body, random);
        return;
    }
    auto& z = body.zombie();
    ZombieProfile p;
    const auto first = random.next_double();
    p.follow_bonus = (first - random.next_double()) * .11485;
    p.knockback_bonus = random.next_double() * .05;
    const bool piglin = body.kind == EntityKind::zombified_piglin;
    p.reinforcements = piglin ? 0. : random.next_double() * .1;
    z.left_handed = random.next_float() < .05f;
    z.baby = random.next_float() < .05f;
    if (piglin) {
        p.equipment[0] = {items::golden_sword, 1};
        if (bundle.protocol == 772) p.drop_chances[0] = .085f;
    } else if (body.kind == EntityKind::drowned) {
        // Keep the hand draws independent. A shell may accompany a weapon.
        if (random.next_float() < .1f) {
            p.equipment[0] = {random.next_int(16) < 10 ? items::trident : items::fishing_rod, 1};
            if (bundle.protocol == 772) p.drop_chances[0] = .085f;
        }
        if (random.next_float() < .03f) {
            p.equipment[1] = {items::nautilus_shell, 1};
            p.drop_chances[1] = 2.f;
        }
    } else if (random.next_float() < (hard ? .05f : .01f)) {
        p.equipment[0] = {random.next_int(3) ? items::iron_shovel : items::iron_sword, 1};
        if (bundle.protocol == 772) p.drop_chances[0] = .085f;
    }
    if (!z.loadout.set(std::move(p))) throw std::logic_error("invalid prepared zombie");
    keep_random(body, random);
}

// More of them break doors or pick up loot where the difficulty is high, and
// none below a regional difficulty of 2 (probe creatures/spawn_flags). Another
// stream than the one that the creature keeps.
void prepare_talents(RuleContext& ctx, Entity& body, LevelRandom random) {
    const auto local = regional_difficulty(ctx.difficulty(), ctx.sky().day_time,
                                           ctx.inhabited_time(contracts::chunk_of(contracts::block_of(body.position))));
    const float share = std::clamp((local - 2.f) / 2.f, 0.f, 1.f);
    auto& z = body.zombie();
    z.can_pick_up_loot = random.next_float() < .55f * share;
    // Every tenth, and every leader, of which there are half as many.
    const bool tenth = random.next_float() < .1f * share, leader = random.next_float() < .05f * share;
    z.can_break_doors = tenth || leader;
}
} // namespace

void prepare_undead(RuleContext& ctx, Entity& body) {
    // The optional spawn preparation is distinct from an explicit {}.
    // Sample the observed modifiers on a separate stream. Its initial
    // seed and exact choices are local to Circuit.
    const auto seed = ctx.random_draws([](auto& r) { return r.next_long(); });
    prepare_loadout(body, LevelRandom(seed), ctx.bundle(), !body.skeleton_family() && ctx.difficulty() == 3);
    if (!body.skeleton_family()) prepare_talents(ctx, body, LevelRandom(seed ^ 0x5851f42d4c957f2dLL));
    if (body.kind == EntityKind::zombie_villager) prepare_resident(ctx, body, true, true);
}

void run_undead(RuleContext& ctx, EntityId id, Entity& initial) {
    const auto opening = initial.position;
    const auto kind = initial.kind;
    const auto remove = [&](RemovalReason reason) {
        ctx.record(TraceKind::entity_removed, contracts::block_of(opening), id.value,
                   static_cast<std::uint64_t>(reason), reason == RemovalReason::hurt ?
                       static_cast<std::uint64_t>(kind) : 0);
        ctx.remove_entity(id);
    };
    if (!ctx.difficulty()) {
        remove(RemovalReason::despawned);
        return;
    }
    if (kind == EntityKind::zombie_villager && village::cure(ctx, initial)) return;
    if ((kind == EntityKind::zombie || kind == EntityKind::husk) &&
        initial.zombie().health > 0 && !initial.zombie().no_ai &&
        initial.zombie().conversion_time == 0) {
        convert_undead(ctx, initial);
        return;
    }
    if (kind == EntityKind::skeleton && initial.skeleton().health > 0 && !initial.skeleton().no_ai &&
        initial.skeleton().in_snow_time >= 140 && initial.skeleton().conversion_time == 0) {
        convert_undead(ctx, initial);
        return;
    }
    // Opening contact can create drops. Use a fresh reference afterwards.
    animal::check_breathing(ctx, initial);
    const bool piglin = kind == EntityKind::zombified_piglin;
    if (ctx.peek_entity(id)->undead().health) tick_undead_effects(ctx, id);
    auto& e = *ctx.entity(id);
    ++e.tick_count;
    auto& z = e.undead();
    if (z.restored_hurt) --z.restored_hurt;
    z.age_wound();
    if (z.player_credit) --z.player_credit;
    if (e.animal_attacker().present()) assign_attacker(e, advance_attacker(e));
    if (kind == EntityKind::zombie_villager) {
        e.edit_resident().cooled = ctx.bundle().protocol == 769 && !z.activity.arrow_fire;
    } else z.cooled = ctx.bundle().protocol == 769 && !z.activity.arrow_fire;
    if (!z.health && ++z.death_time == 20) {
        remove(RemovalReason::hurt);
        return;
    }
    if (!z.no_ai) z.pitch = 0;
    if (z.health) daylight(ctx, e);
    const bool archer = e.skeleton_family();
    const auto scale = !archer && e.zombie().baby ? .5f : 1.f;
    const auto follow = (archer ? 16. : 35.) * (1. + z.loadout.get().follow_bonus.value_or(0.));
    if (piglin && z.health && !z.no_ai) e.piglin().angry_speed = !e.zombie().baby && e.piglin().anger_time > 0;
    const auto bonus = piglin && e.piglin().angry_speed ? .05 : 0.;
    const auto& dimensions = *entity_descriptor(kind);
    const HostileProfile profile{static_cast<float>(dimensions.width) * scale, static_cast<float>(dimensions.height) * scale,
                                 archer ? .25f : static_cast<float>(e.zombie().speed() + bonus),
                                 archer ? *entity_eye_height(e) : e.zombie().eyes(),
                                 std::clamp(follow, 0., 2048.), zombie_combat(e).damage,
                                 z.no_ai, z.no_gravity, z.persistent ||
                                     (kind == EntityKind::zombie_villager &&
                                      (e.resident().curing >= 0 || e.resident().profile.data.xp > 0))};
    if (z.health && !sense_hostile(ctx, e, profile)) {
        remove(RemovalReason::despawned);
        return;
    }
    // Thorns can kill the attacker and clear its target and cooldown
    // during the swing. A corpse must not take a second swing at a mob.
    auto& hunter = *ctx.entity(id);
    const bool alive = hunter.undead().health > 0;
    std::optional<contracts::Vec3> prey;
    if (alive) prey = targets::hunt(ctx, hunter, profile);
    if (alive) {
        auto& current = *ctx.entity(id);
        auto& active = current.undead();
        const bool ready = archer || current.zombie().throw_delay ||
                           (!active.activity.unseen && active.activity.attack_delay < 10);
        active.aggressive = active.activity.hunting() && ready;
    }
    // A skeleton horse carries its archer. Sensing and firing still run
    // above, while the horse owns locomotion, falls and pressure plates.
    if (archer) {
        const auto vehicle = ctx.vehicle_of(id);
        const auto* horse = vehicle.value ? ctx.peek_entity(vehicle) : nullptr;
        if (horse && horse->jockey() == id) return;
    }
    if (const auto distance = walk_hostile(ctx, id, profile, alive, prey)) land(ctx, id, *distance);
    animal::check_floor(ctx, *ctx.peek_entity(id), opening);
    animal::check_cauldron(ctx, id, opening);
    check_animal_plates(ctx, *ctx.peek_entity(id));
}

} // namespace circuit::gameplay::detail

namespace circuit::gameplay {
Entity ruin_resident(contracts::Vec3 feet, LevelRandom& random, const contracts::VersionBundle& bundle) {
    Entity actor{EntityKind::drowned};
    actor.position = feet;
    actor.zombie().persistent = true;
    // Drowned equipment has independent weapon and shell draws. Neither
    // draw uses the difficulty gate for iron tools on land.
    detail::prepare_loadout(actor, LevelRandom(random.next_long()), bundle, false);
    return actor;
}
} // namespace circuit::gameplay
