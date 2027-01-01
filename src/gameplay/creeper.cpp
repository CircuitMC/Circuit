// SPDX-License-Identifier: AGPL-3.0-only
#include "natural_gear.hpp"
#include "pale_heart.hpp"
#include "creaking.hpp"
#include "woodland.hpp"
#include "sniffers.hpp"
#include "trader.hpp"
#include "hive.hpp"
#include "bees.hpp"
#include "marine.hpp"
#include "flock.hpp"
#include "companions.hpp"
#include "guardians.hpp"
#include "night_flight.hpp"
#include "shell.hpp"
#include "snowman.hpp"
#include "mount.hpp"
#include "wild_care.hpp"
#include "wither.hpp"
#include "boat.hpp"
#include "raiders.hpp"
#include "raid.hpp"
#include "spells.hpp"
#include "happy_ghast.hpp"
#include "nether_mobs.hpp"
#include <circuit/gameplay/equipment.hpp>
#include "stand.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/hut_resident.hpp>
#include "area_cloud.hpp"
#include "sensor.hpp"
#include "creeper.hpp"
#include "village_command.hpp"
#include "regional_difficulty.hpp"
#include "warden_brain.hpp"
#include "village_life.hpp"
#include "gifts.hpp"
#include "equipped_life.hpp"
#include "player_spawn.hpp"
#include "enderman_attention.hpp"
#include "ground_walk.hpp"
#include "internal.hpp"
#include "armadillo.hpp"
#include "goats.hpp"
#include "precipitation.hpp"
#include "animal_attacker.hpp"
#include "animal_environment.hpp"
#include "creature_targets.hpp"
#include "creeper_hit.hpp"
#include "fall.hpp"
#include "hostile.hpp"
#include "airborne.hpp"
#include "witch.hpp"
#include "cat.hpp"
#include "breeze.hpp"
#include "mob_blocks.hpp"
#include "plate_internal.hpp"
#include <circuit/contracts/creeper_event.hpp>
#include <circuit/gameplay/animal_motion.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <algorithm>
#include <array>
#include <stdexcept>

namespace circuit::gameplay::animal {
void check_cauldron(RuleContext&, EntityId, contracts::Vec3 opening);
} // namespace circuit::gameplay::animal

namespace circuit::gameplay {
namespace {
// Cats and ocelots do not leave in the first 2400 turns after they appear or load.
constexpr std::uint32_t stray_age = 2400;
void initialize_mob(Entity& actor, LevelRandom random, bool black_cats, std::int64_t day_time) {
    const auto first = random.next_double();
    auto& c = actor.hostile_mob();
    c.follow_bonus = (first - random.next_double()) * .11485;
    c.left_handed = random.next_float() < .05f;
    // Explicit NBT bypasses this initializer, including an explicit {}.
    if (actor.kind == EntityKind::warden) actor.mob().warden.edit().dig_cooldown = 1200;
    if (actor.slime_family()) {
        auto& state = actor.mob().slime;
        state.size = static_cast<std::uint8_t>(1U << random.next_int(3));
        c.health = state.maximum();
    }
    if (actor.kind == EntityKind::witch) actor.mob().edit_witch().can_join_raid = true;
    if (actor.kind == EntityKind::cat) {
        actor.mob().edit_cat().profile.variant = black_cats ? contracts::CatVariant::all_black :
            static_cast<contracts::CatVariant>(random.next_int(detail::moon_brightness(day_time) == 1.f ? 11 : 10));
    }
    detail::keep_random(actor, random);
}
} // namespace

Entity hut_resident(EntityKind kind, contracts::Vec3 feet, LevelRandom& random,
                    const contracts::VersionBundle& bundle, bool black_cats, std::int64_t day_time) {
    if ((kind != EntityKind::witch && kind != EntityKind::cat) ||
        !bundle.rules || bundle.rules->id != contracts::portal_rules ||
        (bundle.protocol != 769 && bundle.protocol != 772) ||
        !contracts::within_border(feet) || !bundle.world.contains_position_y(feet.y))
        throw std::invalid_argument("invalid swamp hut resident");
    Entity actor{kind};
    actor.position = feet;
    actor.mob().persistent = true;
    initialize_mob(actor, LevelRandom(random.next_long()), black_cats, day_time);
    if (bundle.protocol == 769) {
        if (kind == EntityKind::witch) actor.mob().edit_witch().cooled = true;
        else actor.mob().edit_cat().cooled = true;
    }
    return actor;
}
} // namespace circuit::gameplay

namespace circuit::gameplay::detail {
void prepare_hostile_mob(RuleContext& ctx, Entity& actor) {
    // An armor stand is no creature: nothing about it is drawn (arms_draw_back).
    if (actor.kind == EntityKind::armor_stand && ctx.bundle().rules->id == contracts::portal_rules) {
        equipped::prepare(ctx, actor);
        return;
    }
    initialize_mob(actor, LevelRandom(ctx.random_draws([](auto& r) { return r.next_long(); })),
                   actor.kind == EntityKind::cat && ctx.black_cat_site(contracts::block_of(actor.position)),
                   actor.kind == EntityKind::cat ? ctx.sky().day_time : 0);
    if (equipped_kind(actor.kind)) equipped::prepare(ctx, actor);
    bless_spider(ctx, actor);
    if (actor.kind == EntityKind::villager) {
        actor.edit_resident().can_pick_up = true;
        prepare_resident(ctx, actor, true, false);
    }
}

namespace {

void tick_effects(RuleContext& ctx, EntityId id) {
    auto list = ctx.peek_entity(id)->animal_effects();
    if (list.empty()) return;
    for (auto it = list.begin(); it != list.end();) {
        auto& body = *ctx.entity(id);
        const auto& top = it->levels.front();
        const auto time = top.duration == effects::infinite
            ? static_cast<std::int32_t>(body.tick_count % 0x7fffffff) : top.duration;
        auto& hp = body.hostile_mob().health;
        if (hp && effects::acts(it->id, time, top.amplifier)) {
            const auto scale = 1U << std::min(5, top.amplifier);
            const bool undead = body.undead_effects();
            const auto effect = undead && (it->id == 5 || it->id == 6) ? 11 - it->id : it->id;
            if (effect == 5 || (effect == 9 && !undead)) {
                const auto maximum = body.maximum_health();
                hp = std::min(maximum, hp + (effect == 5 ? 4U * scale : 1U));
            } else if (effect == 6 || effect == 19 || (effect == 18 && !undead && hp > 1.f && !body.spider_family())) {
                const auto source = effect == 6 ? contracts::animal_arrow_event::instant_damage :
                                    effect == 19 ? contracts::animal_arrow_event::wither : 0U;
                expose_hostile_mob(ctx, id, TraceKind::animal_magic_hurt, effect == 6 ? 6.f * scale : 1.f, source);
            }
        }
        if (effects::tick(*it).ended) it = list.erase(it);
        else ++it;
    }
    if (!ctx.entity(id)->set_splash_effects(std::move(list))) throw std::logic_error("invalid hostile effect tick");
}

// A goal changes the direction used on the next turn. A manual ignition
// takes precedence before every count, even with AI disabled.
bool countdown(RuleContext& ctx, Entity& body) {
    namespace event = contracts::creeper_event;
    auto& c = body.creeper();
    if (c.ignited) c.swell_dir = 1;
    if (c.swell_dir > 0) {
        if (!c.swell) {
            vibration::offer(ctx, {vibration::Event::prime_fuse, body.position, body.uuid});
            const auto sound = std::bit_cast<std::uint32_t>(c.silent ? 0.f : .5f);
            ctx.record(TraceKind::creeper_fuse, block_of(body.position), body.id.value, sound,
                       event::payload(event::Action::start, body.position));
        }
        ++c.swell;
    } else if (c.swell) {
        --c.swell;
    }
    return c.swell >= c.fuse;
}

void decide(RuleContext& ctx, Entity& body) {
    namespace event = contracts::creeper_event;
    auto& c = body.creeper();
    if (c.no_ai) return;
    const auto& a = c.activity;
    const bool inflating = c.swell_dir > 0;
    c.swell_dir = -1;
    if (!a.unseen && a.hunting()) {
        std::optional<contracts::Vec3> at;
        if (a.victim != entity::Uuid{}) {
            if (const auto* target = ctx.find_leash_holder(a.victim)) at = target->position;
        } else if (const auto target = ctx.presence_of(a.target)) at = target->position;
        if (at) {
            const auto p = *at;
            const auto x = p.x - body.position.x, y = p.y - body.position.y, z = p.z - body.position.z;
            const double squared = x * x + y * y + z * z;
            if (squared < 9. || (inflating && squared <= 49.)) c.swell_dir = 1;
        }
    }
    if (inflating && c.swell_dir < 0 && !c.ignited) {
        ctx.record(TraceKind::creeper_fuse, block_of(body.position), body.id.value, 0,
                   event::payload(event::Action::cancel, body.position));
    }
}

// Heat is sampled before travel. A lava block directly beneath the
// support point counts even before the body enters the fluid.
void temperature(RuleContext& ctx, Entity& e) {
    auto& a = e.mob().edit_equipped();
    if (a.remaining && mounts::steered(ctx, e)) --a.remaining;
    if (e.mob().no_ai) return;
    const auto heat = [&](double y) {
        const auto p = contracts::block_of(contracts::Vec3{e.position.x, y, e.position.z});
        return ctx.world().contains_y(p.y) && is_lava(ctx.block(p));
    };
    a.shivering = !(heat(e.position.y) || heat(e.position.y - .5000001) || in_lava(ctx, entity_box(e)));
}
void land(RuleContext& ctx, EntityId id, double distance) {
    auto& actor = *ctx.entity(id);
    if (actor.kind == EntityKind::allay || actor.kind == EntityKind::armor_stand ||
        actor.kind == EntityKind::wither || actor.kind == EntityKind::shulker ||
        actor.kind == EntityKind::bat || actor.kind == EntityKind::bee || actor.kind == EntityKind::parrot ||
        actor.kind == EntityKind::phantom || actor.kind == EntityKind::snow_golem ||
        actor.kind == EntityKind::breeze || actor.kind == EntityKind::cat || actor.fire_mob() || actor.kind == EntityKind::iron_golem || actor.kind == EntityKind::magma_cube ||
        !actor.hostile_mob().health ||
        water_at(ctx, entity_box(actor)).inside) return;
    // The opening countdown already happened. A landing can leave as
    // few as five further steps, including on an otherwise harmless fall.
    if (actor.kind == EntityKind::creeper) {
        auto& c = actor.creeper();
        if (c.fuse > 5 && c.swell < c.fuse - 5) {
            const auto limit = static_cast<double>(c.fuse - 5);
            c.swell = static_cast<std::uint16_t>(std::min(limit, c.swell + 1.5 * distance));
        }
    }
    const bool last = ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    const auto safe = AnimalMotionEffects::read(actor.animal_effects()).safe_fall_distance() + (actor.kind == EntityKind::goat ? 10.f : 0.f);
    const bool mount = mounts::mount(actor.kind);
    const auto points = mount ? fall_points(static_cast<float>(distance) * .5f, (safe + 3.f) * .5f, last)
                              : fall_points(static_cast<float>(distance), safe, last);
    if (points <= 0) return;
    const auto riders = mounts::rideable(actor.kind) ? mounts::passengers(actor) : mounts::Riders{};
    expose_hostile_mob(ctx, id, TraceKind::animal_fall_hurt, static_cast<float>(points));
    if (riders[0] != contracts::PlayerKey{}) mounts::fall(ctx, riders, distance, mount ? static_cast<float>(points) : 0.f);
}

// The final death step replaces the parent, independently of item
// and experience rules. Plan all children before the first insertion,
// which can relocate the parent's record.
void split_slime(RuleContext& ctx, const Entity& parent) {
    const auto& old = parent.mob();
    if (old.slime.size <= 1) return;
    auto random = own_random(parent);
    const auto count = static_cast<unsigned>(2 + random.next_int(3));
    if (!ctx.final_ids() || !ctx.can_spawn_linked(count))
        throw std::overflow_error("cannot reserve split slime identities");
    std::array<Entity, 4> children;
    const auto offset = .52f * old.slime.size * .25f;
    for (unsigned i = 0; i < count; ++i) {
        auto& child = children[i];
        child.set_kind(parent.kind);
        child.position = {parent.position.x + (i & 1 ? offset : -offset), parent.position.y + .5,
                          parent.position.z + (i & 2 ? offset : -offset)};
        // Like the parent, a child may lie above the ceiling or below the
        // floor. Only the limits of an entity position keep it at the parent.
        if (!contracts::within_border(child.position)) {
            child.position.x = parent.position.x;
            child.position.z = parent.position.z;
        }
        if (child.position.y >= ctx.world().min_y + ctx.world().height + 4096.) child.position.y = parent.position.y;
        auto& m = child.mob();
        m.slime.size = old.slime.size / 2;
        m.health = m.slime.maximum();
        m.persistent = old.persistent;
        m.no_ai = old.no_ai;
        m.no_gravity = old.no_gravity;
        m.silent = old.silent;
        m.invulnerable = old.invulnerable;
        m.left_handed = old.left_handed;
        m.tags = old.tags;
        m.yaw = m.head_yaw = random.next_float() * 360.f;
        if (!child.set_animal_name(parent.animal_name(), parent.animal_name_visible()))
            throw std::logic_error("invalid split slime name");
        if (!child.set_splash_effects(parent.animal_effects()))
            throw std::logic_error("invalid split slime effects");
        keep_random(child, LevelRandom{random.next_long()});
    }
    for (unsigned i = 0; i < count; ++i) {
        const auto fresh = ctx.spawn_entity(children[i]);
        record_spawn(ctx, fresh, children[i]);
    }
}
} // namespace

void run_hostile_mob(RuleContext& ctx, EntityId id, Entity& initial) {
    const auto opening = initial.position;
    const auto kind = initial.kind;
    const auto remove = [&](RemovalReason reason) {
        ctx.record(TraceKind::entity_removed, block_of(opening), id.value, static_cast<std::uint64_t>(reason),
                   reason == RemovalReason::hurt ? static_cast<std::uint64_t>(kind) : 0);
        ctx.remove_entity(id);
    };
    if (!ctx.difficulty() && kind != EntityKind::iron_golem && kind != EntityKind::cat &&
        kind != EntityKind::villager && kind != EntityKind::shulker && !peaceful_equipped(kind) &&
        kind != EntityKind::hoglin && kind != EntityKind::piglin) {
        remove(RemovalReason::despawned);
        return;
    }
    // A turn that skips walking still spends a tick of the route's life.
    if (const auto trip = initial.ground_roam(); trip && !trip->at_door() && initial.tick_count - trip->started >= GroundRoam::limit)
        cancel_roam(initial);
    if (kind == EntityKind::creaking) {
        if (!hearts::advance(ctx,initial)) {
            remove(RemovalReason::despawned);
            return;
        }
        if (std::get<contracts::CreakingData>(initial.mob().equipped().profile.data).crumbling) {
            ++initial.tick_count;
            return;
        }
    }
    if (kind == EntityKind::creeper && initial.creeper().health && countdown(ctx, initial)) {
        // Damage, destruction and new drops may all invalidate initial.
        const Entity source = initial;
        detonate_creeper(ctx, source);
        emit_creeper_cloud(ctx, source);
        remove(RemovalReason::exploded);
        return;
    }
    if (equine(kind)) {
        auto& m = initial.mob();
        m.health = std::min(m.health, initial.maximum_health());
    }
    if (initial.slime_family()) {
        // In 769 the first observer can see Health 20 on a small
        // explicit summon. The first living update applies its cap.
        auto& m = initial.mob();
        m.health = std::min(m.health, initial.maximum_health());
    }
    animal::check_breathing(ctx, initial);
    if (kind == EntityKind::armor_stand && stand::retire(ctx, id)) return;
    // Splitting copies each remaining effect before its twentieth
    // duration decrement. No later parent turn can consume it.
    const auto& pending = ctx.peek_entity(id)->hostile_mob();
    if ((kind != EntityKind::slime && kind != EntityKind::magma_cube) || pending.death_time != 19)
        tick_effects(ctx, id);
    if (kind == EntityKind::skeleton_horse) mounts::spring_trap(ctx, id);
    if (kind == EntityKind::wither) wither::advance(ctx, *ctx.entity(id));
    // Area damage and an expired vex's wound can append drops.
    if (raid_actor(kind) && ctx.peek_entity(id)->mob().health > 0.f)
        raiders::advance(ctx, *ctx.entity(id));
    if (wild_kind(kind) && care::mature(ctx, id)) return;
    if (kind == EntityKind::armadillo) armadillos::advance(ctx, *ctx.entity(id));
    if (kind == EntityKind::goat) goats::advance(ctx,*ctx.entity(id));
    if (kind == EntityKind::sniffer) sniffers::advance(ctx,*ctx.entity(id));
    if (woodland::family(kind)) woodland::advance(ctx,id);
    if (kind == EntityKind::bee) bees::advance(ctx, *ctx.entity(id));
    if (kind == EntityKind::bee && hives::enter(ctx, *ctx.entity(id))) return;
    if (kind == EntityKind::parrot && pets::perch(ctx, *ctx.peek_entity(id))) return;
    auto& body = *ctx.entity(id);
    ++body.tick_count;
    auto& c = body.hostile_mob();
    if (kind == EntityKind::enderman && body.mob().enderman.restored_hurt) --body.mob().enderman.restored_hurt;
    const auto refresh = [&](auto& state) {
        state.speed_attribute = true;
        state.cooled = ctx.bundle().protocol == 769 && !c.activity.arrow_fire;
        if (state.restored_hurt) --state.restored_hurt;
    };
    if (kind == EntityKind::wandering_trader && c.health) {
        auto& delay = contracts::wildlife::as<contracts::wildlife::WanderingTrader>(
            body.mob().edit_equipped().profile).despawn;
        if (delay > 0 && !trader::customer(ctx,id) && !--delay) {
            remove(RemovalReason::despawned);
            return;
        }
        trader::advance(ctx,body);
    }
    if (equipped_kind(kind)) equipped::advance(ctx, body);
    if (mounts::expires(ctx,body)) {
        mounts::release(ctx, body);
        remove(RemovalReason::despawned);
        return;
    }
    if (mounts::mount(kind)) mounts::advance(ctx, body);
    if (kind == EntityKind::happy_ghast) happy::advance(ctx, body);
    if (kind == EntityKind::strider) temperature(ctx, body);
    if (body.fire_mob()) refresh(body.mob().edit_airborne());
    if (kind == EntityKind::witch) refresh(body.mob().edit_witch());
    if (kind == EntityKind::breeze) refresh(body.mob().edit_breeze());
    if (kind == EntityKind::cat) refresh(body.mob().edit_cat());
    if (kind == EntityKind::villager) refresh(body.edit_resident());
    if ((kind == EntityKind::squid || kind == EntityKind::glow_squid) && c.hurt_time == 10 && !c.silent)
        ctx.record(kind == EntityKind::squid ? TraceKind::squid_squirt : TraceKind::glow_squid_squirt,
                   contracts::block_of(body.position), id.value);
    c.age_wound();
    if (c.player_credit) --c.player_credit;
    if (body.animal_attacker().present()) assign_attacker(body, advance_attacker(body));
    if (!c.health && ++c.death_time == 20) {
        if (body.slime_family()) split_slime(ctx, body);
        remove(RemovalReason::hurt);
        return;
    }
    if (equipped_kind(kind) && equipped::convert(ctx, body)) return;
    auto species = ground_body(body);
    const auto follow = std::clamp(body.attribute(contracts::AttributeKey::follow_range, species.follow,
        {{c.follow_bonus.value_or(0.), contracts::AttributeOperation::add_multiplied_base}}), 0., 2048.);
    if (!body.saved_attributes().empty()) {
        species.speed = static_cast<float>(body.attribute(contracts::AttributeKey::movement_speed, species.speed));
        species.attack = static_cast<float>(body.attribute(contracts::AttributeKey::attack_damage, species.attack));
    }
    HostileProfile profile{species.width, species.height, species.speed, species.eyes, follow, species.attack,
                                 c.no_ai, c.no_gravity, c.persistent || kind == EntityKind::iron_golem || kind == EntityKind::villager ||
                             (kind == EntityKind::enderman && !body.mob().enderman.carried.is_air()) ||
                             (kind == EntityKind::cat && body.mob().cat().profile.owner.has_value()),
                             (kind == EntityKind::cat || kind == EntityKind::ocelot) && body.tick_count <= stray_age};
    if (kind == EntityKind::axolotl && contracts::wildlife::as<contracts::wildlife::Axolotl>(
            body.mob().equipped().profile).from_bucket) profile.persistent = true;
    if (kind == EntityKind::tadpole || kind == EntityKind::turtle || kind == EntityKind::frog ||
        kind == EntityKind::sniffer) profile.persistent = true;
    std::optional<contracts::Vec3> prey;
    bool alive = c.health > 0.f;
    if (alive && kind == EntityKind::parrot) flight::chatter(ctx, body);
    if (raid_actor(kind)) {
        if (const auto weapon = equipment::weapon(body.mob().equipped().profile.gear[0].item))
            profile.attack += weapon->damage;
        if (raider(kind) && std::get<contracts::RaiderData>(body.mob().equipped().profile.data).raid)
            profile.persistent = true;
    }
    if (kind == EntityKind::witch && raids::joined(ctx, body)) profile.persistent = true;
    if (nether::pig(kind)) {
        if (const auto weapon = equipment::weapon(body.mob().equipped().profile.gear[0].item))
            profile.attack += weapon->damage;
        if (body.mob().equipped().profile.young()) profile.speed *= 1.2f;
    }
    if (kind == EntityKind::shulker) {
        shell::advance(ctx, id);
        animal::check_floor(ctx, *ctx.peek_entity(id), opening);
        animal::check_cauldron(ctx, id, opening);
        check_animal_plates(ctx, *ctx.peek_entity(id));
        return;
    }
    if (creaking::bound(body)) profile.persistent = true;
    if (alive && kind == EntityKind::phantom) night_flight::sunlight(ctx, body);
    if (kind == EntityKind::snow_golem) {
        profile.persistent = true;
        if (alive && !profile.no_ai) prey = snowman::attack(ctx, body);
    } else if (kind == EntityKind::wither) {
        profile.persistent = true;
        if (alive && !profile.no_ai) prey = wither::attack(ctx, body);
    } else if (peaceful_equipped(kind)) {
        // These animals leave like monsters do.
        const bool stray = kind == EntityKind::ocelot &&
            !contracts::wildlife::as<contracts::wildlife::Ocelot>(body.mob().equipped().profile).trusting;
        if (!stray && kind != EntityKind::bat && kind != EntityKind::squid && kind != EntityKind::glow_squid &&
            kind != EntityKind::dolphin && kind != EntityKind::axolotl) profile.persistent = true;
        else if (alive && !keep_animal(ctx, body, profile)) {
            remove(RemovalReason::despawned);
            return;
        }
        if (kind == EntityKind::armor_stand) {
            const auto& s = std::get<contracts::StandData>(body.mob().equipped().profile.data);
            if (s.marker || c.no_gravity) return;
        }
        if (kind == EntityKind::camel && std::get<contracts::MountData>(body.mob().equipped().profile.data).last_pose < 0)
            profile.speed = 0;
        if (kind == EntityKind::allay && alive && !profile.no_ai) prey = gifts::gather(ctx, id);
        if (llama_kind(kind) && alive && !profile.no_ai && body.mob().equipped().spit_delay)
            prey = mounts::spit(ctx, body);
        else if (mounts::mount(kind) || kind == EntityKind::strider) prey = mounts::herd(ctx, body);
        else if (wild_kind(kind) && alive && !profile.no_ai) {
            const auto& data = body.mob().equipped().profile;
            const bool sitting = (kind == EntityKind::wolf && contracts::wildlife::as<contracts::wildlife::Wolf>(data).sitting) ||
                (kind == EntityKind::parrot && contracts::wildlife::as<contracts::wildlife::Parrot>(data).sitting);
            if (woodland::family(kind) && (prey = woodland::goal(ctx,body))) {
                if (kind == EntityKind::rabbit) profile.speed *= 1.15f;
            } else if (kind == EntityKind::wandering_trader) {
                prey = trader::goal(ctx,body);
                if (body.mob().equipped().drink || trader::customer(ctx,id)) profile.speed = 0.f;
                else if (prey) profile.speed *= .5f;
            } else if (kind == EntityKind::sniffer && (prey = sniffers::approach(body))) {
                if (!sniffers::still(body)) profile.speed *= 1.25f;
            } else if (goats::occupied(body)) {
                prey = goats::approach(body);
                profile.speed *= .625f;
            } else if (armadillos::curled(body)) {
                profile.speed = 0.f;
            } else if (auto goal = pets::goal(ctx, body)) {
                prey = goal;
                if (sitting) profile.speed = 0;
            } else if (kind == EntityKind::bee && (prey = bees::goal(ctx, body))) {
                // Pollination, flight to the hive and defence take priority over ordinary courtship.
            } else if (auto selected = marine::hunt(ctx, body)) prey = selected;
            else prey = mounts::herd(ctx, body);
        }
    } else if (kind == EntityKind::villager) {
        if (alive) {
            profile.speed *= body.resident().panic ? .8f : .5f;
            profile.follow = std::max(profile.follow, 48.);
            prey = village::turn(ctx, body);
            // Entering or leaving bed can move the resident to another column.
            auto& actor = *ctx.entity(id);
            if (actor.resident().sleeping) {
                cancel_roam(actor);
                return;
            }
            // At one of its sites it stands beside it, and does not end its
            // way on top (villagers: one cell from its composter all day).
            if (const auto trip = actor.ground_roam(); trip && !prey) {
                const auto& v = actor.resident();
                for (const auto& site : {v.home, v.work, v.meeting, v.potential_job})
                    if (site && site->position == trip->goal) {
                        cancel_roam(actor);
                        break;
                    }
            }
        } else if (body.resident().sleeping) villager_bed(ctx, id, false);
    } else if (alive && kind == EntityKind::piglin && !profile.no_ai && gifts::pay(ctx, id, prey)) {
        // Admiration suspends ordinary combat and random walking.
    } else if (alive && !profile.no_ai && (kind == EntityKind::piglin || kind == EntityKind::hoglin) &&
               (prey = nether::avoid(ctx, *ctx.entity(id)))) {
        profile.speed *= 1.3f;
    } else if (alive && !profile.no_ai && kind == EntityKind::hoglin &&
               (prey = mounts::herd(ctx, *ctx.entity(id)))) {
        profile.speed *= .6f;
    } else if (alive && kind == EntityKind::warden) {
        if (!wardens::turn(ctx, id, profile, prey)) {
            remove(RemovalReason::despawned);
            return;
        }
    } else if (alive) {
        auto& current = *ctx.entity(id);
        if (!profile.no_ai) current.hostile_mob().pitch = 0;
        if (!sense_hostile(ctx, current, profile)) {
            remove(RemovalReason::despawned);
            return;
        }
        // A lethal Thorns reply clears both the player and the swing cooldown.
        const auto* attacker = ctx.peek_entity(id);
        const bool spider = attacker->spider_family();
        alive = attacker->hostile_mob().health > 0.f;
        if (alive && (kind == EntityKind::creeper || spider))
            prey = targets::hunt(ctx, *ctx.entity(id), profile);
        if (kind == EntityKind::creeper) {
            decide(ctx, *ctx.entity(id));
            if (!profile.no_ai && ctx.entity(id)->creeper().swell_dir < 0)
                if (const auto away = avoid_predator(ctx, *ctx.entity(id))) prey = away;
        }
        if (alive && spider && !profile.no_ai) {
            if (auto avoid = avoid_predator(ctx,*ctx.entity(id))) {
                prey = avoid;
                profile.speed *= 1.2f;
            }
        }
        if (guardians::aquatic(kind)) {
            if (!profile.no_ai) guardians::turn(ctx, id);
        } else if (kind == EntityKind::phantom) {
            if (!profile.no_ai) prey = night_flight::turn(ctx, id);
        } else if (kind == EntityKind::cat) {
            prey = cat_turn(ctx, *ctx.entity(id));
        } else if (kind != EntityKind::giant && kind != EntityKind::creaking && ctx.peek_entity(id)->uses_mob_payload()) {
            if (alive) prey = hunt_ground_mob(ctx, *ctx.entity(id), profile);
            if (raid_actor(kind)) {
                auto& current = *ctx.entity(id);
                const auto& m = current.mob();
                if (!m.health || m.no_ai || (m.activity.target == contracts::PlayerKey{} && m.victim == entity::Uuid{}))
                    raiders::lost_target(current);
                if (m.health && m.activity.target == contracts::PlayerKey{} && m.victim == entity::Uuid{})
                    spells::idle(ctx, current);
            }
            if (kind == EntityKind::silverfish && silverfish_blocks(ctx, id, *ctx.entity(id))) return;
            if (!profile.no_ai && ctx.peek_entity(id)->fire_mob())
                prepare_airborne_attack(ctx, *ctx.entity(id), profile, prey);
            if (!profile.no_ai && kind == EntityKind::witch)
                witch_turn(ctx, *ctx.entity(id), prey);
            if (!profile.no_ai && kind == EntityKind::breeze)
                breeze::turn(ctx, *ctx.entity(id), prey);
        }
    }
    if (raider(kind)) {
        const auto vehicle = ctx.vehicle_of(id);
        const auto* mount = vehicle.value ? ctx.peek_entity(vehicle) : nullptr;
        if (mount && mount->jockey() == id) {
            boats::follow(ctx, id);
            return;
        }
    }
    if (const auto distance = walk_hostile(ctx, id, profile, alive, prey)) land(ctx, id, *distance);
    if (kind == EntityKind::goat) goats::contact(ctx,id);
    animal::check_floor(ctx, *ctx.peek_entity(id), opening);
    if (mounts::rideable(kind) || kind == EntityKind::ravager) mounts::sync(ctx, *ctx.entity(id));
    if (kind == EntityKind::armor_stand && stand::retire(ctx, id)) return;
    animal::check_cauldron(ctx, id, opening);
    check_animal_plates(ctx, *ctx.peek_entity(id));
    if (kind == EntityKind::armor_stand) boats::stand_among_carts(ctx, id);
    if ((kind == EntityKind::blaze || kind == EntityKind::strider) && alive) {
        const auto& current = *ctx.peek_entity(id);
        if (water_at(ctx, entity_box(current)).inside || climate::rain_at(ctx, block_of(current.position))) {
            namespace cue = contracts::animal_arrow_event;
            expose_hostile_mob(ctx, id, TraceKind::animal_environment_hurt, 1.f,
                               cue::environment_flags(cue::Environment::drown));
        }
    }
    if (kind == EntityKind::snow_golem && alive) snowman::trail(ctx, id);
    if (kind == EntityKind::enderman && alive) enderman::react(ctx, id);
}

} // namespace circuit::gameplay::detail
