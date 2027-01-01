// SPDX-License-Identifier: AGPL-3.0-only
#include "creaking.hpp"
#include "woodland.hpp"
#include "sniffers.hpp"
#include "marine.hpp"
#include "flock.hpp"
#include "guardians.hpp"
#include "night_flight.hpp"
#include "mount.hpp"
#include "raiders.hpp"
#include "spells.hpp"
#include "happy_ghast.hpp"
#include "nether_mobs.hpp"
#include "team_rules.hpp"
#include "village_life.hpp"
#include "gifts.hpp"
#include <circuit/gameplay/entity_height.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include "egg_raid.hpp"
#include "hostile.hpp"
#include "wither.hpp"
#include "airborne.hpp"
#include "breeze.hpp"
#include "slime.hpp"
#include "bow_effects.hpp"
#include "block_ray.hpp"
#include "creature_drag.hpp"
#include "entity_bearing.hpp"
#include "door_breaking.hpp"
#include "door_keeping.hpp"
#include "ground_walk.hpp"
#include "enderman_attention.hpp"
#include "internal.hpp"
#include "landing_sound.hpp"
#include "block_path.hpp"
#include "armadillo.hpp"
#include "goats.hpp"
#include "attack_pace.hpp"
#include "sight_range.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/animal_motion.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace circuit::gameplay::detail {
void begin_anger(Entity& actor, contracts::PlayerKey target) {
    auto random = own_random(actor);
    auto& mood = actor.piglin();
    mood = {.angry_at = target, .anger_time = 400 + static_cast<std::int32_t>(random.next_int(401)),
            .sound_delay = static_cast<std::uint8_t>(1 + random.next_int(20)),
            .alert_delay = static_cast<std::uint8_t>(80 + random.next_int(41))};
    keep_random(actor, random);
}

namespace {
using contracts::Vec3;

struct Steering {
    HostileActivity& activity;
    float& yaw;
    float& pitch;
    float& head_yaw;
};

Steering controls(Entity& e) {
    const auto state = [](auto& m) { return Steering{m.activity, m.yaw, m.pitch, m.head_yaw}; };
    if (e.has_ground_body()) return state(e.hostile_mob());
    return e.undead_family() ? state(e.undead()) : state(e.endermite());
}

// Whether the clock runs faster, from groups of 40 to 100 idle mobs of each
// kind on both official servers. Real light adds nothing to the kinds that
// always count as bright.
enum class Haste : std::uint8_t { never, in_light, always };
Haste haste(EntityKind kind) noexcept {
    using enum EntityKind;
    switch (kind) {
    case witch: case pillager: case vindicator: case evoker: case illusioner: case ravager: case vex: case blaze:
        return Haste::always;
    case bat: case squid: case glow_squid: case dolphin: case axolotl: case ghast: case slime: case magma_cube: case hoglin:
        return Haste::never;
    default: return Haste::in_light;
    }
}

// The hostile inactivity clock in Minecraft Wiki's Mob spawning table
// advances faster in internal light above 12. A frozen AI omits the
// ordinary step but keeps the bright-cell increment.
bool keep_hostile(RuleContext& ctx, Entity& actor, HostileActivity& activity,
                  HostileProfile profile, double distance_squared) {
    constexpr double close = 32. * 32., limit = 128. * 128.;
    if (profile.persistent || distance_squared < close) {
        activity.idle_ticks = 0;
        return true;
    }
    const bool observed = std::isfinite(distance_squared);
    if (observed && distance_squared > limit) return profile.settling;
    if (activity.idle_ticks < 601) {
        const auto lit = [&] {
            const auto at = contracts::block_of(actor.position);
            const auto darken = ctx.sky().darken;
            return ctx.block_light(at) > 12 || (darken < 3 && ctx.sky_light(at) > 12 + darken);
        };
        const auto mood = haste(actor.kind);
        const bool bright = mood == Haste::always || (mood == Haste::in_light && lit());
        const auto advance = (profile.no_ai ? 0 : 1) + (bright ? 2 : 0);
        activity.idle_ticks = static_cast<std::uint16_t>(std::min(601, activity.idle_ticks + advance));
    }
    if (profile.settling || !observed || distance_squared == close || activity.idle_ticks <= 600) return true;
    auto random = own_random(actor);
    const bool keep = random.next_int(800) != 0;
    keep_random(actor, random);
    return keep;
}

// A direct grievance can alert other piglins. A recipient starts its
// own clocks (begin_anger) without immediately flooding the next group.
void alert_piglins(RuleContext& ctx, const Entity& source, double follow) {
    // The measured alert region extends one extra block toward each
    // positive axis. The vertical expansion is ten blocks either way.
    const auto p = source.position;
    const physics::Aabb unit{p.x, p.y, p.z, p.x + 1., p.y + 1., p.z + 1.};
    const auto player = source.piglin().angry_at;
    for (const auto id : entities_intersecting(ctx, unit.inflate(follow, 10., follow))) {
        const auto* other = ctx.peek_entity(id);
        if (!other || other->kind != EntityKind::zombified_piglin || other->zombie().no_ai ||
            !other->zombie().health || other->piglin().angry_at != contracts::PlayerKey{}) continue;
        auto& ally = *ctx.entity(id);
        begin_anger(ally, player);
        ally.zombie().activity.target = player;
        ally.zombie().activity.victim = {};
    }
}

void advance_anger(RuleContext& ctx, Entity& e, double follow, bool engaged) {
    auto& mood = e.piglin();
    if (mood.pending) {
        begin_anger(e, mood.angry_at);
        if (engaged) alert_piglins(ctx, e, follow);
        return;
    }
    if (!mood.anger_time) return;
    if (!engaged && !--mood.anger_time) {
        mood = {};
        return;
    }
    auto random = own_random(e);
    if (mood.sound_delay && !--mood.sound_delay) {
        const float first = random.next_float();
        const auto pitch = ((first - random.next_float()) * .2f + (e.zombie().baby ? 1.5f : 1.f)) * 1.8f;
        if (!e.undead().silent) projectile_sound(ctx, TraceKind::piglin_angry_sound, e.id, e.position, pitch);
    }
    if (engaged && mood.alert_delay && !--mood.alert_delay) {
        alert_piglins(ctx, e, follow);
        mood.alert_delay = static_cast<std::uint8_t>(80 + random.next_int(41));
    }
    keep_random(e, random);
}

struct Aim {
    Vec3 origin, velocity;
};

// Both bow and spear releases start just below eye height and aim
// above the target's feet, with extra lift over longer distances.
std::optional<Aim> aim_at(RuleContext& ctx, const Entity& actor, Vec3 target, double height,
                          double eyes, LevelRandom& flight) {
    auto origin = actor.position;
    origin.y += eyes;
    origin.y -= .1f;
    if (actor.uuid == entity::Uuid{} || !entity_level(ctx, origin.y) ||
        !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(origin)))) return {};
    const double dx = target.x - origin.x;
    const double dz = target.z - origin.z;
    const double dy = target.y + height / 3. - origin.y + std::hypot(dx, dz) * .2;
    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (length < 1.e-4) return {};
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1))
        throw std::overflow_error("cannot reserve an undead projectile identity");

    // Fit the observed velocity envelope with the existing triangular
    // projectile spread. Keep its draws independent of the next chase.
    const auto spread = .0172275 * (14 - 4 * static_cast<int>(ctx.difficulty()));
    const auto component = [&](double direction) {
        const auto first = flight.next_double();
        return (direction / length + (first - flight.next_double()) * spread) * 1.6f;
    };
    return Aim{origin, {component(dx), component(dy), component(dz)}};
}

// A held spear starts a ranged attack even at point-blank distance.
// The projectile carries a copy of the hand, including its durability.
void throw_trident(RuleContext& ctx, Entity& actor, Vec3 target, double height) {
    const auto& z = actor.drowned();
    auto random = own_random(actor);
    LevelRandom flight(random.next_long());
    const auto aim = aim_at(ctx, actor, target, height, z.eyes(), flight);
    if (!aim) return;
    const auto feet = actor.position;
    Entity spear(EntityKind::trident);
    spear.position = aim->origin;
    spear.velocity = aim->velocity;
    auto& shot = spear.trident();
    shot.mob_owner = actor.uuid;
    shot.projectile = z.loadout.get().equipment[0];
    shot.fire = ctx.bundle().protocol == 769 ? -1 : 0;
    const auto v = spear.velocity;
    shot.yaw = arrow_angle(v.z, v.x);
    shot.pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
    const auto pitch = 1.f / (.8f + random.next_float() * .4f);
    keep_random(spear, flight);
    keep_random(actor, random);
    const bool silent = actor.undead().silent;
    const auto id = ctx.spawn_entity(spear);
    record_spawn(ctx, id, spear);
    projectile_sound(ctx, TraceKind::trident_throw_sound, id, feet, silent ? 0.f : pitch);
}

void shoot(RuleContext& ctx, Entity& actor, Vec3 target, double height, const ItemStack& bow) {
    auto random = own_random(actor);
    LevelRandom flight(random.next_long());
    const auto aim = aim_at(ctx, actor, target, height, *entity_eye_height(actor), flight);
    if (!aim) return;
    const auto feet = actor.position;
    Entity arrow(EntityKind::arrow);
    arrow.position = aim->origin;
    arrow.velocity = aim->velocity;
    auto& shot = arrow.arrow().shot.emplace();
    shot.set_mob_owner(actor.uuid);
    shot.weapon = bow;
    shot.has_origin = shot.pickup_disabled = true;
    if (actor.kind == EntityKind::stray || actor.kind == EntityKind::bogged) {
        // Both releases encode these as ordinary arrows with a full
        // duration custom effect. Tipped arrows use a different scale.
        const auto* data = ctx.data();
        if (!data) return;
        const auto& item = actor.kind == EntityKind::stray ? data->stray_arrow : data->bogged_arrow;
        if (item.item != items::arrow || item.components.empty()) return;
        shot.projectile = item;
    }
    const auto v = arrow.velocity;
    shot.yaw = arrow_angle(v.z, v.x);
    shot.pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
    const auto effects = bow_effects(ctx.data(), bow);
    shot.power = effects.power;
    shot.punch = effects.punch;
    if (effects.flame || actor.kind == EntityKind::wither_skeleton) arrow.arrow().fire = 2000;
    // The launch data contains a per-arrow double, even with an
    // unenchanted bow. Use a local triangular fit for its variation.
    const auto first = flight.next_double();
    const auto damage = 2. + .11 * ctx.difficulty() + (first - flight.next_double()) * .57425;
    if (!arrow.set_arrow_damage(damage)) throw std::logic_error("invalid archer damage");
    const auto pitch = 1.f / (.8f + random.next_float() * .4f);
    keep_random(arrow, flight);
    keep_random(actor, random);
    const bool illusion = actor.kind == EntityKind::illusioner;
    const bool silent = illusion ? actor.mob().silent : actor.undead().silent;
    const auto id = ctx.spawn_entity(arrow);
    record_spawn(ctx, id, arrow);
    if (!silent) projectile_sound(ctx, illusion ? TraceKind::illusioner_shoot : TraceKind::skeleton_shoot, id, feet, pitch);
}

bool strafe(RuleContext& ctx, Entity& e, Vec3& speed, Vec3 delta) {
    const double dx = delta.x - e.position.x, dz = delta.z - e.position.z;
    const auto distance = std::hypot(dx, dz);
    if (distance < 1.e-4 || std::hypot(distance, delta.y - e.position.y) > 15.) return false;
    // After closing in, both releases use half-strength longitudinal
    // and lateral thrust. Infer the current heading from the saved
    // velocity. The first pass goes to the left of the line of aim.
    const auto x = dx / distance, z = dz / distance;
    bool retreat = speed.x * x + speed.z * z < 0;
    bool right = speed.x * z - speed.z * x > 0;
    if (e.tick_count % 20 == 0) {
        auto random = own_random(e);
        if (random.next_float() < .3f) right = !right;
        if (random.next_float() < .3f) retreat = !retreat;
        keep_random(e, random);
    }
    if (distance < 7.5) retreat = true;
    if (distance > 13.) retreat = false;
    const auto step = .25f * (ctx.bundle().protocol == 769 ? .98f : 1.f) * .125f;
    const auto forward = retreat ? -step : step;
    const auto lateral = right ? step : -step;
    speed.x += forward * x + lateral * z;
    speed.z += forward * z - lateral * x;
    e.skeleton().yaw = e.skeleton().head_yaw;
    return true;
}

} // namespace

// Unknown illumination does not authorize either acquiring or forgetting a
// target. Both species still initiate combat at block light eleven.
std::optional<bool> spider_bright(RuleContext& ctx, const Entity& body) {
    const auto at = contracts::block_of(body.position);
    if (!ctx.spawn_light_ready(contracts::chunk_of(at))) return {};
    const auto darken = ctx.sky().darken;
    return ctx.block_light(at) >= 12 || (darken < 4 && ctx.sky_light(at) >= 12 + darken);
}

namespace {
bool lose_interest(RuleContext& ctx, Entity& body) {
    if (body.spider().player_credit || !spider_bright(ctx, body).value_or(false)) return false;
    // Observed daylight releases vary with the encounter. Keep the
    // sampling model local to the actor, including after a warm restart.
    auto random = own_random(body);
    const bool abandon = random.next_int(100) == 0;
    keep_random(body, random);
    return abandon;
}

bool spider_leap(Entity& e, Vec3 goal, Vec3& speed) {
    if (!e.on_ground || e.spider().climbing || e.spider().activity.unseen) return false;
    const double dx = goal.x - e.position.x, dy = goal.y - e.position.y, dz = goal.z - e.position.z;
    const double horizontal = dx * dx + dz * dz;
    const auto distance = horizontal + dy * dy;
    if (distance < 4 || distance > 16 || horizontal < 1.e-7) return false;
    auto random = own_random(e);
    const bool leap = random.next_int(5) == 0;
    keep_random(e, random);
    if (!leap) return false;

    // Both endpoints are inclusive. On level ground the first vertical
    // position changes by 0.4f, but the horizontal impulse is a double.
    const double length = std::sqrt(horizontal);
    speed = {dx / length * .4 + speed.x * .2, .4f, dz / length * .4 + speed.z * .2};
    e.spider().activity.waypoint = 0;
    cancel_roam(e);
    return true;
}

// The same leap at a creature: 34 were recorded on each server, all from
// between two and four blocks away. A spider in flight does not leap.
bool leap_at_creature(RuleContext& ctx, Entity& e, Vec3 goal, Vec3& speed) {
    if (!e.spider_family() || e.spider().activity.victim == entity::Uuid{}) return false;
    const auto* prey = ctx.find_leash_holder(e.spider().activity.victim);
    return prey && prey->position == goal && spider_leap(e, goal, speed);
}

// Whether a ranged undead stays where it can aim, and moves it sideways.
bool keep_distance(RuleContext& ctx, Entity& e, Vec3& speed, Vec3 target) {
    if (e.skeleton_family()) return e.skeleton().sight_ticks == 20 && strafe(ctx, e, speed, target);
    const auto p = e.position;
    return e.kind == EntityKind::drowned && e.drowned().sight_ticks == 5 &&
           std::hypot(target.x - p.x, target.y - p.y, target.z - p.z) <= 10.;
}

void pursue_player(RuleContext& ctx, Entity& e, Vec3& speed, HostileProfile profile, bool wet) {
    const auto m = controls(e);
    auto& a = m.activity;
    const auto target = ctx.presence_of(a.target);
    // Rule sets before v15 keep no trips, only the next cell.
    const bool trips = ctx.bundle().rules->id == contracts::portal_rules;
    const auto trip = e.ground_roam();
    const bool under_way = trips ? trip && trip->heading : a.waypoint != 0;
    if (!target || (!e.on_ground && !(trips && wet) && !under_way && !(e.spider_family() && e.spider().climbing))) return;
    const auto from = e.position, to = target->position;
    const double distance = std::hypot(from.x - to.x, from.y - to.y, from.z - to.z);
    if (!wet && !raid_actor(e.kind) && e.spider_family() && spider_leap(e, to, speed)) return;
    const bool stands = (raid_actor(e.kind) && raiders::stand(e, distance)) ||
        (e.skeleton_family() && e.skeleton().sight_ticks == 20 && strafe(ctx, e, speed, to)) ||
        (e.kind == EntityKind::piglin && e.mob().equipped().profile.gear[0].item == items::crossbow && !a.unseen && distance <= 7.) ||
        (((e.kind == EntityKind::drowned && e.drowned().sight_ticks == 5) ||
          (e.kind == EntityKind::witch && e.mob().witch().seen == 5)) && distance <= 10.);
    if (stands) {
        a.waypoint = 0;
        cancel_roam(e);
        return;
    }
    const GroundWalker walker{profile.width, profile.height, profile.speed, profile.follow};
    const auto goal = contracts::block_of(target->position);
    if (trips) pursue_ground(ctx, e, walker, goal, m.yaw, speed, e.spider_family());
    else (void)steer_ground(ctx, e, walker, goal, a.waypoint, m.yaw, speed, e.spider_family());
}
} // namespace

bool raiders::ranged(RuleContext& ctx, Entity& e, Vec3 target, double height) {
    if (occupied(e) || spells::combat(ctx, e) || e.kind == EntityKind::evoker) return true;
    if (e.kind == EntityKind::pillager) {
        (void)nether::crossbow(ctx, e, target, height);
        return true;
    }
    if (e.kind != EntityKind::illusioner) return false;
    auto& state = e.mob().edit_equipped();
    const auto& hands = state.profile.gear;
    const auto& bow = hands[hands[0].item == items::bow ? 0 : 1];
    if (bow.item != items::bow) {
        lost_target(e);
        return true;
    }
    if (state.sight < 20) ++state.sight;
    if (state.shot_delay && --state.shot_delay) return true;
    if (state.charge < 20) {
        ++state.charge;
        state.charging = true;
    } else {
        state.charge = 0;
        state.charging = false;
        state.shot_delay = 20;
        shoot(ctx, e, target, height, bow);
    }
    return true;
}

bool keep_animal(RuleContext& ctx, Entity& e, HostileProfile profile) {
    double nearest = std::numeric_limits<double>::infinity();
    if (const auto player = ctx.nearest_player(e.position, nearest)) {
        const auto dx = player->position.x - e.position.x, dy = player->position.y - e.position.y,
                   dz = player->position.z - e.position.z;
        nearest = dx * dx + dy * dy + dz * dz;
    }
    return keep_hostile(ctx, e, e.hostile_mob().activity, profile, nearest);
}

void face(Entity& e, Vec3 eyes, Vec3 at) {
    const auto m = controls(e);
    const double dx = at.x - eyes.x, dz = at.z - eyes.z;
    m.head_yaw = arrow_angle(dx, dz) - 90.f;
    m.pitch = std::clamp(-arrow_angle(std::hypot(dx, dz), at.y - eyes.y), -30.f, 30.f);
}

bool aim_weapon(RuleContext& ctx, Entity& e, Vec3 at, double height) {
    if (e.skeleton_family()) {
        auto& s = e.skeleton();
        const auto& hands = s.loadout.get().equipment;
        const auto& bow = hands[0].item == items::bow ? hands[0] : hands[1];
        if (bow.item != items::bow) return false;
        if (s.sight_ticks < 20) ++s.sight_ticks;
        if (s.shot_delay && --s.shot_delay) return true;
        if (s.draw < 20) ++s.draw;
        else {
            s.draw = 0;
            const bool hard = ctx.difficulty() == 3;
            s.shot_delay = e.kind == EntityKind::bogged ? (hard ? 50 : 70) : (hard ? 20 : 40);
            shoot(ctx, e, at, height, bow);
        }
        return true;
    }
    if (e.kind != EntityKind::drowned || e.drowned().loadout.get().equipment[0].item != items::trident) return false;
    auto& z = e.drowned();
    if (z.sight_ticks < 5) ++z.sight_ticks;
    if (!z.throw_delay) z.throw_delay = 40;
    else if (!--z.throw_delay) {
        z.throw_delay = 40;
        throw_trident(ctx, e, at, height);
    }
    return true;
}

void lose_aim(Entity& e) {
    if (e.skeleton_family()) {
        auto& s = e.skeleton();
        s.sight_ticks = 0;
        if (s.shot_delay) --s.shot_delay;
        if (s.draw && s.draw < 20) ++s.draw;
    } else if (e.kind == EntityKind::drowned) {
        auto& z = e.drowned();
        z.sight_ticks = 0;
        if (z.throw_delay) --z.throw_delay;
    }
}

void lower_weapon(Entity& e) {
    if (e.skeleton_family()) {
        auto& s = e.skeleton();
        s.draw = s.shot_delay = s.sight_ticks = 0;
    } else if (e.kind == EntityKind::drowned) e.drowned().throw_delay = e.drowned().sight_ticks = 0;
}

bool sense_hostile(RuleContext& ctx, Entity& e, HostileProfile profile) {
    if (e.kind == EntityKind::iron_golem) village::protect(ctx, e);
    const auto m = controls(e);
    auto& a = m.activity;
    if (a.attack_delay) --a.attack_delay;
    const auto square = [](double x) { return x * x; };
    double nearest = std::numeric_limits<double>::infinity();
    double best = square(profile.follow);
    std::optional<Presence> focus;
    bool seen{};
    const auto eye = [&](const Presence& p) {
        const auto pose = ctx.player_pose(p.player);
        return Vec3{p.position.x, p.position.y + (pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f), p.position.z};
    };
    const Vec3 start{e.position.x, e.position.y + profile.eyes, e.position.z};
    const bool tall = e.kind == EntityKind::enderman;
    bool watching{};
    const bool neutral = e.kind == EntityKind::zombified_piglin;
    // Anger and a stare name their player; only a search can miss one.
    const bool searching = a.target == contracts::PlayerKey{} && !neutral && !tall && e.kind != EntityKind::iron_golem;
    // A daylight restriction on drowned checks the player's water
    // contact even for a saved target or recent attacker. A shaded
    // location alone does not lift it. Thunder can darken the sky.
    const bool aquatic = e.kind == EntityKind::drowned && ctx.dimension() == contracts::DimensionId::overworld &&
                         ctx.sky().darken < 4;
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const double distance = square(p.position.x - e.position.x) + square(p.position.y - e.position.y) +
                                square(p.position.z - e.position.z);
        nearest = std::min(nearest, distance);
        if (profile.no_ai || (raid_actor(e.kind) && !raiders::armed(e))) continue;
        if (e.kind == EntityKind::giant || e.kind == EntityKind::creaking) continue;
        if (guardians::aquatic(e.kind) || e.kind == EntityKind::phantom || e.kind == EntityKind::cat || e.kind == EntityKind::villager) continue;
        if (e.kind == EntityKind::ghast && a.target == contracts::PlayerKey{} &&
            std::abs(p.position.y - e.position.y) > 4.) continue;
        if (neutral && p.player != e.piglin().angry_at) continue;
        if (a.victim != entity::Uuid{} || (e.uses_mob_payload() && e.mob().victim != entity::Uuid{})) continue;
        if (e.kind == EntityKind::iron_golem && (!ctx.difficulty() || e.mob().player_created ||
                                                 p.player != e.mob().angry_at)) continue;
        if (distance > best || (a.target != contracts::PlayerKey{} && p.player != a.target)) continue;
        if (team_rules::allied(ctx, p.player, e.uuid)) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar) continue;
        const auto& player = *inv->avatar;
        if (!survival_like(player.game_mode) || player.dimension != ctx.dimension() || player.living.dead ||
            player.living.health <= 0 || player.awaiting_credits || player.position != p.position) continue;
        if (searching && distance > square(sight::range(e.kind, profile.follow, *inv, ctx.player_pose(p.player)))) continue;
        if (nether::fighter(e.kind) && (!ctx.difficulty() || !nether::hostile(e, *inv))) continue;
        if (aquatic && !water_at(ctx, player::body(p.position, ctx.player_pose(p.player))).inside) continue;
        const bool clear = (e.kind == EntityKind::vex && a.target == p.player) ||
                           !detail::first_block(ctx, start, eye(p), detail::RayPurpose::item);
        if (!clear && a.target == contracts::PlayerKey{}) continue;
        const bool gazing = tall && clear && enderman::looking(*inv, eye(p), start);
        if (tall && !enderman::accepts(e.mob(), p.player, gazing)) continue;
        if (focus && distance == best && p.player > focus->player) continue;
        watching = gazing;
        focus = p;
        seen = clear;
        best = distance;
    }
    if (!keep_hostile(ctx, e, a, profile, nearest)) return false;
    if (guardians::aquatic(e.kind) || e.kind == EntityKind::phantom) return true;
    if (e.kind == EntityKind::giant) {
        a.target = {};
        a.unseen = a.search_delay = a.waypoint = 0;
        e.mob().victim = {};
        return true;
    }
    if (e.kind == EntityKind::creaking) return creaking::attend(ctx,e,profile);
    if (tall && !enderman::attend(e, focus, watching, seen, best)) return true;
    if (e.kind == EntityKind::iron_golem && !profile.no_ai) {
        auto& guard = e.mob();
        const bool engaged = focus && (seen || a.unseen < 60);
        if (!engaged && guard.anger_time && !--guard.anger_time) guard.angry_at = {};
    }
    if (neutral && !profile.no_ai) advance_anger(ctx, e, profile.follow, focus && (seen || a.unseen < 60));
    if (a.victim != entity::Uuid{}) return true; // targets::hunt runs its clocks.
    if (focus && e.spider_family() && a.target != contracts::PlayerKey{} && lose_interest(ctx, e))
        focus.reset();
    if (!focus || (!seen && a.unseen == 60)) {
        if (a.target != contracts::PlayerKey{}) cancel_roam(e); // the way led to it
        a.target = {};
        a.unseen = a.waypoint = a.search_delay = 0;
        lower_weapon(e);
        return true;
    }
    if (a.target == contracts::PlayerKey{}) {
        if (e.spider_family() && spider_bright(ctx, e).value_or(true)) return true;
        // Acquisition varied across identical trials. Circuit samples the
        // saved private stream and never advances the level's random.
        if (a.search_delay) {
            --a.search_delay;
            return true;
        }
        auto random = detail::own_random(e);
        const bool acquire = random.next_int(10) == 0;
        detail::keep_random(e, random);
        if (!acquire) {
            a.search_delay = 1;
            return true;
        }
        a.target = focus->player;
        if (e.kind == EntityKind::piglin) nether::sound(ctx, e, TraceKind::piglin_angry);
    }
    if (!seen) {
        ++a.unseen;
        if (raid_actor(e.kind)) raiders::lost_target(e);
        lose_aim(e);
        return true;
    }
    a.unseen = 0;
    const auto to = eye(*focus);
    face(e, start, to);
    if (e.fire_mob() || e.kind == EntityKind::witch || e.kind == EntityKind::breeze) return true; // Independent ranged attack clocks.
    if (raid_actor(e.kind) &&
        raiders::ranged(ctx, e, focus->position, player::body({}, ctx.player_pose(focus->player)).max_y))
        return true;
    if (e.kind == EntityKind::piglin &&
        nether::crossbow(ctx, e, focus->position, player::body({}, ctx.player_pose(focus->player)).max_y))
        return true;
    if (e.slime_family()) return true; // Contact, not the pursuit goal, attacks.
    if (e.kind == EntityKind::creeper) return true; // Count down in place of a melee strike.
    // The new projectile can move the entity array.
    if (aim_weapon(ctx, e, focus->position, player::body({}, ctx.player_pose(focus->player)).max_y)) return true;
    // With the player at X=1.5, both releases hit at 2.8282856634137614
    // and miss at the next double. Expand each horizontal face after
    // applying the observed single-precision widths of both bodies.
    if (!a.attack_delay) {
        const auto shape = player::body({}, ctx.player_pose(focus->player));
        const auto box = physics::box_at(focus->position, static_cast<float>(shape.max_x - shape.min_x),
                                         static_cast<float>(shape.max_y - shape.min_y));
        const double reach = e.kind == EntityKind::vex ? 0. : melee_reach_padding;
        if (!detail::entity_box(e).inflate(reach, 0, reach).intersects(box)) return true;
        a.attack_delay = attack_interval(e.kind, nether::boar(e.kind) && e.mob().equipped().profile.young());
        hostile_swing(ctx, e, focus->player, profile.attack);
    }
    return true;
}

namespace {
// The fluid adjustment happens after ordinary drag, even for NoAI.
// Flowing lava can support buoyancy without a solid collision surface.
void buoyancy(RuleContext& ctx, Entity& e, Vec3 position, const HostileProfile& body) {
    if (e.kind != EntityKind::strider || !in_lava(ctx, physics::box_at(position, body.width, body.height))) return;
    const auto p = contracts::block_of(position);
    if (position.y >= p.y + .5 - 1.e-7 && !is_lava(ctx.block(p.relative(contracts::Direction::up)))) {
        e.on_ground = true;
    } else {
        auto& v = e.velocity;
        v = {v.x * .5, v.y * .5 + .05, v.z * .5};
    }
}
} // namespace

std::optional<double> walk_hostile(RuleContext& ctx, EntityId id, HostileProfile profile, bool alive,
                                   std::optional<Vec3> prey) {
    // A player death can append entities, and so can a door that falls.
    // Reacquire after resolving it.
    if (const auto* at = ctx.peek_entity(id); at && at->ground_roam() && at->ground_roam()->at_door()) {
        auto goal = prey;
        const auto& mind = controls(*ctx.entity(id)).activity;
        if (const auto seen = goal ? std::nullopt : ctx.presence_of(mind.target)) goal = seen->position;
        door_breaking::turn(ctx, id, {profile.width, profile.height, profile.speed, profile.follow},
                            alive && !profile.no_ai, goal);
    }
    auto* actor = ctx.entity(id);
    if (!actor) return {};
    auto& e = *actor;
    const auto m = controls(e);
    auto p = e.position;
    if (alive && e.kind == EntityKind::happy_ghast && happy::stationary(e)) {
        cancel_roam(e);
        return {};
    }
    // A saddled player's movement packets already moved this body.
    if (alive && ((mounts::mount(e.kind) && !llama_kind(e.kind) && e.mob().equipped().riders[0] != contracts::PlayerKey{} &&
                   !mounts::equipped(e, 0).empty()) ||
                  (e.kind == EntityKind::strider && mounts::steered(ctx, e)))) {
        cancel_roam(e);
        e.velocity = {};
        buoyancy(ctx, e, p, profile);
        if (e.on_ground && e.fall_distance > 0) return std::exchange(e.fall_distance, 0.);
        return {};
    }
    // Both releases keep NoAI creatures at their current feet. The
    // older release still damps stored motion with double precision.
    if (profile.no_ai) {
        cancel_roam(e);
        if (e.slime_family()) e.mob().slime.was_on_ground = e.on_ground;
        if (ctx.bundle().protocol == 769) {
            e.velocity.x *= .98;
            e.velocity.y *= .98;
            e.velocity.z *= .98;
        }
        for (auto* part : {&e.velocity.x, &e.velocity.y, &e.velocity.z}) if (std::abs(*part) < .003) *part = 0.;
        // Bats rise and fall slowly also without a mind (lift_kinds_a).
        if (e.kind == EntityKind::bat) e.velocity.y *= .6;
        // A squid's speed keeps falling, though it stays (own_kinds_stop_carts).
        if (e.kind == EntityKind::squid || e.kind == EntityKind::glow_squid) {
            if (!profile.no_gravity) e.velocity.y = (e.velocity.y - .08) * .98f;
        }
        buoyancy(ctx, e, p, profile);
        return {};
    }
    auto v = e.velocity;
    if (std::abs(v.x) < .003) v.x = 0;
    if (std::abs(v.y) < .003) v.y = 0;
    if (std::abs(v.z) < .003) v.z = 0;
    // A blaze descends more slowly even while it has no target.
    if (e.kind == EntityKind::blaze && !e.on_ground && v.y < 0.) v.y *= .6;
    const auto water = e.undead_family() || e.has_ground_body() ? water_at(ctx, entity_box(e)) : InWater{};
    if (water.inside) {
        v.x += water.push.x;
        v.y += water.push.y;
        v.z += water.push.z;
    }
    // Airborne drowned sink before moving. This also applies on dry
    // land and with NoGravity. Ground contact skips the next impulse.
    const bool pursuing = m.activity.target != contracts::PlayerKey{};
    const bool ways = ctx.bundle().rules->id == contracts::portal_rules;
    // A drowned swims toward what is in water itself, and walks on the bottom
    // toward the shore (nav_water).
    std::optional<Vec3> diving;
    if (ways && alive && e.kind == EntityKind::drowned && water.inside) {
        diving = prey;
        if (const auto target = !prey && pursuing ? ctx.presence_of(m.activity.target) : std::nullopt) diving = target->position;
        const auto at = contracts::block_of(diving.value_or(p));
        if (!ctx.world().contains_y(at.y) || !holds_water_fluid(ctx.block(at))) diving.reset();
    }
    bool glided = false;
    if (e.kind == EntityKind::drowned && !e.on_ground && !diving) v.y -= .008;
    const bool in_reach = e.uses_mob_payload() && e.mob().victim != entity::Uuid{} && !prey;
    const bool cat = e.kind == EntityKind::cat;
    if (cat && e.mob().cat().crouching) profile.speed *= .6f;
    if (cat && e.mob().cat().sprinting) profile.speed *= 1.33f;
    if (e.kind == EntityKind::enderman && e.mob().enderman.aggressive) profile.speed += .15f;
    if (e.kind == EntityKind::witch && e.mob().witch().drinking())
        profile.speed = std::max(0.f, profile.speed - .25f);
    const bool watching = e.kind == EntityKind::enderman &&
                          (e.mob().enderman.gaze_ticks || m.activity.search_delay);
    const bool occupied = e.kind == EntityKind::giant || egg_raid::trampling(e) || creaking::still(e) ||
                          e.kind == EntityKind::armor_stand || armadillos::curled(e) || woodland::still(e) || sniffers::still(e) ||
                          raiders::occupied(e) || (e.ground_roam() && e.ground_roam()->at_door()) ||
                          (mounts::mount(e.kind) && (e.mob().equipped().graze || e.mob().equipped().rear ||
                           std::get<contracts::MountData>(e.mob().equipped().profile.data).last_pose < 0)) ||
                          (mounts::mount(e.kind) && !llama_kind(e.kind) && e.mob().equipped().riders[0] != contracts::PlayerKey{} &&
                           (e.kind == EntityKind::camel ||
                            std::get<contracts::MountData>(e.mob().equipped().profile.data).tame)) || (cat && e.mob().cat().sitting_pose) ||
                          (e.kind == EntityKind::piglin && e.mob().equipped().admire) ||
                          (e.kind == EntityKind::villager && m.activity.search_delay) ||
                          (e.kind == EntityKind::warden &&
                           (e.mob().warden.read().action != WardenAction::idle || m.activity.search_delay));
    const bool walking = alive && !occupied && !watching && !in_reach && (e.kind != EntityKind::creeper || e.creeper().swell_dir < 0);
    // A trip toward a target goes on through water; an idle one ends there.
    const bool hunting = pursuing || prey;
    const bool amphibious = ways && alive && water.inside && !profile.no_ai &&
        (e.kind == EntityKind::turtle || e.kind == EntityKind::frog ||
         (e.kind == EntityKind::axolotl &&
          !contracts::wildlife::as<contracts::wildlife::Axolotl>(e.mob().equipped().profile).playing));
    const bool returning = ways && finishing(e);
    // On land a turtle crawls at a third of its speed (nav_water).
    if (ways && e.kind == EntityKind::turtle && !water.inside) profile.speed *= .33f;
    // Recorded at .8 of its speed toward a mate, also after the birth.
    if (ways && e.kind == EntityKind::rabbit && (returning || (prey && e.mob().equipped().profile.love))) profile.speed *= .8f;
    const auto opening_speed = v;
    if (const auto trip = e.ground_roam(); trip && !trip->at_door() &&
        (!walking || (hunting ? e.tick_count - trip->started >= GroundRoam::limit - 1 :
                      !returning && (water.inside || m.activity.idle_ticks >= 100))))
        cancel_roam(e);
    if (ctx.bundle().rules->id == contracts::portal_rules) m.activity.waypoint = 0;
    if (e.kind == EntityKind::breeze && (pursuing || prey || e.mob().breeze().landing ||
                                         e.mob().breeze().sliding || e.mob().breeze().charging ||
                                         e.mob().breeze().recovering)) {
        cancel_roam(e);
        m.activity.waypoint = 0;
    } else if (e.kind == EntityKind::witch && ((e.mob().witch().drinking() && profile.speed <= 0.f) ||
        (prey && e.mob().witch().seen == 5 && std::hypot(prey->x - p.x, prey->y - p.y, prey->z - p.z) <= 10.))) {
        cancel_roam(e);
        m.activity.waypoint = 0;
    } else if (e.kind == EntityKind::snow_golem && !prey && e.mob().equipped().aim.read().target[0]) {
        cancel_roam(e);
        m.activity.waypoint = 0;
    } else if (goats::occupied(e) && !prey) {
        cancel_roam(e);
        if (alive) goats::drive(e,v);
    } else if (flight::winged(e.kind)) {
        if (!ways || e.kind != EntityKind::bee) cancel_roam(e);
        else glided = true;
        if (alive) {
            flight::steer(ctx, e, v, water.inside, prey);
            if (e.kind == EntityKind::bat && contracts::wildlife::as<contracts::wildlife::Bat>(e.mob().equipped().profile).hanging) {
                e.fall_distance = 0;
                e.on_ground = false;
                return {};
            }
        }
    } else if (amphibious && (prey || returning)) {
        const GroundWalker self{profile.width, profile.height, profile.speed, profile.follow};
        if (const auto to = prey ? next_stop(ctx, e, self, *prey, Medium::water) : last_leg(ctx, e, self, Medium::water)) {
            // Recorded to level off at .1, .15 and .2 blocks a tick (nav_water).
            const double push = e.kind == EntityKind::turtle ? .01 : e.kind == EntityKind::frog ? .015 : .02;
            glide(p, *to, push, push, m.yaw, v);
            m.head_yaw = m.yaw;
        }
        glided = true;
    } else if (walking && diving) {
        // The .02 of every push in a fluid times its speed (nav_water).
        const double push = profile.speed * .02;
        // It throws its trident from where it is, as on land.
        const bool throws = e.drowned().sight_ticks == 5 &&
                            std::hypot(diving->x - p.x, diving->y - p.y, diving->z - p.z) <= 10.;
        if (throws) cancel_roam(e);
        else if (const auto to = next_stop(ctx, e, {profile.width, profile.height, profile.speed, profile.follow}, *diving, Medium::water))
            glide(p, *to, push, push, m.yaw, v);
        glided = true;
    } else if (marine::glides(e.kind, water.inside)) {
        cancel_roam(e);
        if (alive) marine::steer(ctx, e, v, water.inside, prey);
    } else if (guardians::aquatic(e.kind)) {
        cancel_roam(e);
        if (alive) guardians::swim(ctx, e, v, water.inside);
    } else if (e.kind == EntityKind::phantom) {
        cancel_roam(e);
        if (alive && prey) night_flight::steer(e, v, *prey);
    } else if (e.kind == EntityKind::wither) {
        cancel_roam(e);
        if (alive && !profile.no_ai) wither::steer(e, v, prey);
    } else if (e.kind == EntityKind::vex) {
        cancel_roam(e);
        if (alive) raiders::fly(ctx, e, prey, v);
    } else if (e.kind == EntityKind::happy_ghast) {
        cancel_roam(e);
        if (alive) happy::steer(ctx, e, v);
    } else if (e.kind == EntityKind::allay) {
        cancel_roam(e);
        if (alive) gifts::steer(e, prey, v);
    } else if (e.fire_mob()) {
        cancel_roam(e);
        if (alive) steer_airborne(ctx, e, profile, prey, v);
    } else if (e.slime_family()) {
        cancel_roam(e);
        if (alive) {
            const bool lava = e.kind == EntityKind::magma_cube && in_lava(ctx, entity_box(e));
            steer_slime(ctx, e, profile.speed, v, water.inside || lava, pursuing || prey || in_reach);
        }
    } else if (walking && prey && m.activity.victim != entity::Uuid{} && keep_distance(ctx, e, v, *prey)) {
        // An archer aims at a creature as it does at a player.
    } else if (walking && prey && !water.inside && leap_at_creature(ctx, e, *prey, v)) {
    } else if (walking && prey) {
        const auto trip = e.ground_roam();
        if (e.on_ground || water.inside || (trip && trip->heading) || egg_raid::going(e)) {
            const GroundWalker walker{profile.width, profile.height, profile.speed, profile.follow};
            if (egg_raid::going(e)) egg_raid::walk(ctx, e, walker, m.yaw, v);
            else if (ctx.bundle().rules->id == contracts::portal_rules)
                pursue_ground(ctx, e, walker, contracts::block_of(*prey), m.yaw, v);
            else if (std::uint8_t heading{}; e.on_ground)
                (void)steer_ground(ctx, e, walker, contracts::block_of(*prey), heading, m.yaw, v);
        }
    } else if (walking && pursuing) {
        // Line of sight gates attacks, not movement toward a remembered target.
        pursue_player(ctx, e, v, profile, water.inside);
    } else if (walking && (!water.inside || returning) && (raider(e.kind) || e.kind == EntityKind::witch || m.activity.idle_ticks < 100 || returning)) {
        const GroundWalker walker{profile.width, profile.height, profile.speed, profile.follow};
        if (((!raider(e.kind) && e.kind != EntityKind::witch) || !raiders::march(ctx, e, walker, v)) &&
            (m.activity.idle_ticks < 100 || returning))
            roam_ground(ctx, e, walker, m.yaw, m.head_yaw, v);
    }
    // A rabbit moves by hops alone. It rests eleven turns on the ground, where
    // it slides to a stop, and leaves with a tenth of a block more than its push
    // (probe creatures/ways, shapes/gap_1_carpet). Without a way it stays.
    if (walking && e.kind == EntityKind::rabbit && e.on_ground && !water.inside && (v.x != opening_speed.x || v.z != opening_speed.z)) {
        auto& r = contracts::wildlife::as<contracts::wildlife::Rabbit>(e.mob().edit_equipped().profile);
        if (!r.hop) {
            v.y = std::max(v.y, .3);
            const float angle = m.yaw * (std::numbers::pi_v<float> / 180.f);
            v.x -= .1 * table_sin(angle);
            v.z += .1 * table_cos(angle);
            r.hop = 11;
            ctx.record(TraceKind::rabbit_hop,contracts::block_of(p),id.value,e.mob().silent);
        } else v = opening_speed;
    }
    // What does not sink keeps swimming up, and out where the bank stops it.
    if (walking && water.inside && !profile.no_gravity && water.depth > .4 && swims_up(e.kind) && ways) v.y += .04;
    const auto under = ground_cell(ctx, physics::box_at(p, profile.width, profile.height), p, {}, e.on_ground, .5000001);
    const auto drag = e.on_ground && ctx.world().contains_y(under.y) ? slipperiness(ctx.block(under)) * .91f : .91f;
    Vec3 moved{};
    // Contact is latched at the end of movement. The first touch
    // sets the flag and the next sustained collision starts the climb.
    const bool climbing = e.spider_family() && e.spider().climbing;
    if (climbing) {
        v.x = std::clamp(v.x, -.15, .15);
        v.z = std::clamp(v.z, -.15, .15);
        v.y = std::max(-.15, v.y);
    }
    const auto opening = e.on_ground || climbing ? 0. : e.fall_distance;
    const auto step = animal::creature_displacement(e.contact.drag, v);
    const bool grounded = e.on_ground;
    if (walking && ctx.bundle().rules->id == contracts::portal_rules && door_keeping::keeps_doors(e.kind))
        door_keeping::look(ctx, e);
    if (e.kind == EntityKind::vindicator && alive) door_keeping::storm(ctx, e);
    if (e.kind == EntityKind::vex) {
        // Ignore terrain without bypassing the world limits, the
        // resident-chunk test or the relocation event below.
        e.on_ground = false;
        const Vec3 next{p.x + v.x, p.y + v.y, p.z + v.z};
        if (contracts::within_border(next) && entity_level(ctx, next.y)) {
            moved = v;
            p = next;
        } else v = {};
    } else e.on_ground = detail::move_entity(ctx, p, v, step, profile.width, profile.height, &e, &moved);
    if (walking && ctx.bundle().rules->id == contracts::portal_rules &&
        (std::abs(step.x - moved.x) > 1.e-7 || std::abs(step.z - moved.z) > 1.e-7)) {
        door_breaking::meet(ctx, e, p);
    }
    if (e.kind == EntityKind::vindicator && walking && ctx.bundle().rules->id == contracts::portal_rules)
        door_keeping::meet(ctx, e, p, std::abs(step.x - moved.x) > 1.e-7 || std::abs(step.z - moved.z) > 1.e-7);
    if (e.slime_family()) {
        auto& state = e.mob().slime;
        if (e.on_ground && !state.was_on_ground)
            slime_sound(ctx, e, contracts::slime_sound::Action::land, p);
        state.was_on_ground = e.on_ground;
    }
    if (e.spider_family()) {
        const bool contact = std::abs(step.x - moved.x) > 1.e-7 || std::abs(step.z - moved.z) > 1.e-7;
        if (contact && climbing && !water.inside) v.y = .2;
        e.spider().climbing = contact;
    }
    if (alive && e.kind == EntityKind::phantom &&
        (std::abs(step.x - moved.x) > 1.e-7 || std::abs(step.z - moved.z) > 1.e-7)) night_flight::wall(e);
    if (flight::winged(e.kind) || e.kind == EntityKind::phantom || e.on_ground || water.inside || climbing ||
        e.kind == EntityKind::ghast || e.kind == EntityKind::happy_ghast ||
        e.kind == EntityKind::allay || e.kind == EntityKind::vex) e.fall_distance = 0;
    else if (moved.y < 0) {
        // Both releases count each downward step as a float. Only the
        // older one rounds the running sum after every addition.
        e.fall_distance = longer_fall(e.fall_distance, static_cast<float>(-moved.y));
        if (ctx.bundle().rules->falls != contracts::FallDistance::with_landing)
            e.fall_distance = static_cast<float>(e.fall_distance);
    }
    if (alive && !water.inside && ((e.kind == EntityKind::breeze && breeze::jumping(e.mob().breeze())) || goats::launched(e))) {
        // Gravity remains active during a long jump but friction does
        // not resume until the landing action on the next turn.
        e.velocity = {v.x, v.y - (profile.no_gravity ? 0. : .08), v.z};
    } else if (e.kind == EntityKind::ghast || e.kind == EntityKind::happy_ghast ||
        e.kind == EntityKind::allay || e.kind == EntityKind::vex) {
        const auto scale = water.inside ? .8f : in_lava(ctx, entity_box(e)) ? .5f : drag;
        e.velocity = {v.x * scale, v.y * scale, v.z * scale};
    } else if (flight::winged(e.kind) && alive) {
        const auto scale = water.inside ? .8 : .91;
        e.velocity = {v.x * scale, v.y * (e.kind == EntityKind::parrot && v.y < 0. ? .6 : scale), v.z * scale};
    } else if (e.kind == EntityKind::phantom && alive) {
        e.velocity = v;
    } else if (water.inside && (glided || marine::swimmer(e.kind)) && !profile.no_ai && alive) {
        constexpr auto scale = .9f;
        const auto sink = profile.no_gravity || prey || glided || e.kind == EntityKind::dolphin ||
                          e.kind == EntityKind::squid || e.kind == EntityKind::glow_squid ? 0. : .005;
        e.velocity = {v.x * scale, v.y * scale - sink, v.z * scale};
    } else if (water.inside && guardians::aquatic(e.kind) && !profile.no_ai && alive) {
        const auto& aim = e.mob().equipped().aim.read();
        const auto sink = aim.swimming || aim.target[0] ? 0. : .005;
        e.velocity = {v.x * .9f, v.y * .9f - sink, v.z * .9f};
    } else if (double depth = 0; ways && !water.inside && e.kind != EntityKind::strider && !e.fire_mob() && !e.slime_family() &&
               !flight::winged(e.kind) && ctx.world().contains_y(contracts::block_of(e.position).y) &&
               is_lava(ctx.block(contracts::block_of(e.position))) && in_lava(ctx, entity_box(e), &depth)) {
        // Recorded wither skeletons keep half of their speed, but fall more
        // freely while less than .4 deep (nav_water, air_over_lava).
        const double gravity = profile.no_gravity ? 0. : .08;
        e.velocity = {v.x * .5, (depth <= .4 ? v.y * .8f - gravity / 16. : v.y * .5) - gravity / 4., v.z * .5};
    } else if (water.inside) {
        e.velocity = {v.x * .8f, v.y * .8f - (profile.no_gravity ? 0. : .005), v.z * .8f};
        // Against a bank it rises, if there is room above the edge: exactly
        // this much in the next turn in both releases (nav_water).
        if (alive && ctx.bundle().rules->id == contracts::portal_rules &&
            (std::abs(step.x - moved.x) > 1.e-7 || std::abs(step.z - moved.z) > 1.e-7)) {
            const auto over = physics::box_at({p.x + step.x, p.y + .6, p.z + step.z}, profile.width, profile.height);
            if (!in_blocks(ctx, over)) e.velocity.y = .3;
        }
    } else
        e.velocity = {v.x * drag, (v.y - (profile.no_gravity ? 0. : .08)) * .98f, v.z * drag};
    // On slime it loses speed by what is left of its fall now, not by its
    // bounce (low_floors, seen with armor stands).
    if (e.on_ground && ctx.bundle().rules->id == contracts::portal_rules && std::abs(e.velocity.y) < .1) {
        const auto floor = ground_cell(ctx, physics::box_at(p, profile.width, profile.height), p, moved, true, .2);
        if (ctx.world().contains_y(floor.y) && ctx.block(floor).is(BlockType::slime_block)) {
            const double keep = .4 + std::abs(e.velocity.y) * .2;
            e.velocity.x *= keep;
            e.velocity.z *= keep;
        }
    }
    const auto wide = static_cast<std::uint8_t>(std::clamp(static_cast<int>(profile.width) + 1, 1, 4));
    const bool entered = path_anchor(p, wide) != path_anchor(e.position, wide);
    if ((water.inside && entered) || (e.on_ground && (!grounded || entered))) {
        m.activity.waypoint = 0;
        if (!glided && !egg_raid::going(e)) advance_roam(e);
    }
    const bool single = e.has_ground_body() && !climbing && moved.y < 0 &&
                        ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    const bool landing = e.on_ground && !water.inside && (opening > 0 || single);
    buoyancy(ctx, e, p, profile);
    if (e.kind == EntityKind::armor_stand && ctx.bundle().rules->id == contracts::portal_rules) {
        hear_splash(ctx, e, p, moved);
        if (landing) hear_landing(ctx, e, p, moved);
        lift_in_columns(ctx, e.position, p, e.velocity, profile.width, profile.height, false);
        (void)slide_on_honey(ctx, e, e.position, p, e.velocity, profile.width, profile.height, false);
    }
    if (p == e.position) return landing ? std::optional{opening} : std::nullopt;
    if (creaking::bound(e)) {
        const auto home = *std::get<contracts::CreakingData>(e.mob().equipped().profile.data).home;
        const auto range = [&](Vec3 a) { return std::hypot(a.x-home.x-.5,a.y-home.y-.5,a.z-home.z-.5); };
        const double distance = range(p);
        if (distance > 32. && distance > range(e.position)) {
            e.velocity.x = e.velocity.z = 0;
            p.x = e.position.x;
            p.z = e.position.z;
        }
    }
    const auto from = contracts::chunk_of(contracts::block_of(e.position));
    const auto to = contracts::chunk_of(contracts::block_of(p));
    if (from != to) {
        if (!contracts::within_border(p) || !ctx.chunk_generation(to)) {
            e.velocity.x = e.velocity.z = 0;
            p.x = e.position.x;
            p.z = e.position.z;
        } else {
            ctx.record(TraceKind::entity_changed_chunk, contracts::block_of(p), id.value,
                       contracts::pack_chunk(from), contracts::pack_chunk(to));
        }
    }
    const bool last = ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    const auto distance = opening + (last && moved.y < 0 ? static_cast<float>(-moved.y) : 0.f);
    ctx.relocate_entity(id, p);
    return landing ? std::optional{distance} : std::nullopt;
}

} // namespace circuit::gameplay::detail
