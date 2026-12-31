// SPDX-License-Identifier: AGPL-3.0-only
#include "guided.hpp"
#include "campfire_use.hpp"
#include "projectile_vibration.hpp"
#include "body_candidates.hpp"
#include "block_path.hpp"
#include "dragon_hit.hpp"
#include "dragon_parts.hpp"
#include "pottery.hpp"
#include "bell.hpp"
#include "block_ray.hpp"
#include "fishing.hpp"
#include "splash_contact.hpp"
#include "arrow_target.hpp"
#include "projectile_contact.hpp"
#include "firework.hpp"
#include "animal_internal.hpp"
#include "cow_breeding.hpp"
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/items.hpp>
#include "enderman.hpp"
#include "creeper_hit.hpp"
#include "cart.hpp"
#include "entity_travel.hpp"
#include "internal.hpp"
#include "precipitation.hpp"
#include "piston_motion.hpp"
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <cmath>

// Arrows and snowballs, as both official servers move them (checked against
// their traces; minecraft.wiki "Arrow", "Snowball").
//
// An arrow in flight moves by its velocity unless the segment it covers
// meets a block's collision shape first; it then stops 0.05 (in single
// precision) short of the point it hit on every axis it moved along, stuck
// in the ground with no velocity. After the move its velocity loses 1% (40%
// when the arrow started the tick in water) and 0.05 downwards. A burning
// arrow counts its fire down while it flies, after fire and (on 1.21.8)
// lava its box reaches set it burning for at least 160 and 300 ticks (1.21.4
// lava after the count; a stuck arrow burns as long in them and its fire
// does not count), goes out in water it moves into, and primes TNT it hits
// (items_in_fire, entities_in_lava). A stuck
// arrow counts its life up and despawns at 1,200; when no block's shape is
// left within 0.06 of its position it starts falling again in the next tick.
//
// A snowball falls by 0.03, loses 1% of its velocity, then moves the same
// way; it breaks on the first block it hits.
namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;
constexpr double snowball_gravity = 0.03;
constexpr double bottle_gravity = 0.07;
constexpr std::int32_t potion_lifetime = 600;

double sign(double v) { return v > 0.0 ? 1.0 : v < 0.0 ? -1.0 : 0.0; }

using namespace projectile;
} // namespace

namespace projectile {
Vec3 embedded_point(Vec3 at, Vec3 velocity) {
    constexpr double inset = static_cast<double>(0.05f);
    return {at.x - sign(velocity.x) * inset, at.y - sign(velocity.y) * inset, at.z - sign(velocity.z) * inset};
}

void moved(RuleContext& ctx, EntityId id, Vec3 start, Vec3 to) {
    if (to == start) return;
    const auto from = contracts::chunk_of(contracts::block_of(start));
    auto chunk = contracts::chunk_of(contracts::block_of(to));
    // One that outruns the loaded columns waits beside the next one.
    if (from != chunk && !ctx.chunk_generation(chunk)) {
        to = {start.x, to.y, start.z};
        chunk = from;
    }
    if (from != chunk)
        ctx.record(TraceKind::entity_changed_chunk, contracts::block_of(to), id.value, contracts::pack_chunk(from), contracts::pack_chunk(chunk));
    ctx.relocate_entity(id, to);
}

void remove(RuleContext& ctx, EntityId id, Vec3 at, RemovalReason reason) {
    ctx.record(TraceKind::entity_removed, contracts::block_of(at), id.value, static_cast<std::uint64_t>(reason));
    ctx.remove_entity(id);
}

// Whether any block's collision shape meets the box.
bool touches_blocks(RuleContext& ctx, const physics::Aabb& box, std::optional<BlockPos> mover) {
    std::vector<registry::Box> room;
    // What moves in a neighboring cell can still reach into these
    // (carry_honey_b).
    const int far = ctx.bundle().rules->id == contracts::portal_rules ? 1 : 0;
    const auto low = contracts::block_of({box.min_x, box.min_y, box.min_z}), high = contracts::block_of({box.max_x, box.max_y, box.max_z});
    for (auto x = low.x - far; x <= high.x + far; ++x)
        for (auto y = low.y - far; y <= high.y + far; ++y)
            for (auto z = low.z - far; z <= high.z + far; ++z) {
                if (!ctx.world().contains_y(y)) continue;
                const auto s = ctx.block({x, y, z});
                const bool beside = x < low.x || x > high.x || y < low.y || y > high.y || z < low.z || z > high.z;
                if (beside && !s.is(BlockType::moving_piston)) continue;
                if (mover && s.is(BlockType::moving_piston) && moves_along(ctx, *mover, {x, y, z})) continue;
                if (s.is_unloaded()) return true;
                for (const auto& b : boxes_struck(ctx, {x, y, z}, s, room))
                    if (physics::Aabb{x + b.min_x, y + b.min_y, z + b.min_z, x + b.max_x, y + b.max_y, z + b.max_z}.intersects(box)) return true;
            }
    return false;
}

// Fire and lava an arrow's box reaches at `at`: at least 160 and 300 ticks
// of fire; lava only `with_lava`.
void arrow_in_fire(RuleContext& ctx, Vec3 at, std::int32_t& fire, bool with_lava) {
    const auto box = physics::box_at(at, 0.5, 0.5);
    if (fire_contact(ctx, box) >= 0) fire = std::max(fire, 160);
    if (with_lava && in_lava(ctx, box)) fire = std::max(fire, 300);
}

// Both releases rebound arrows, tridents, thrown objects and
// fireballs from the contact plane. The breeze takes no direct
// damage and the projectile keeps its previous owner.
bool deflected(RuleContext& ctx, Entity& shot, EntityId target, float& yaw) {
    if (!target.value || shot.wind_charge()) return false;
    const auto* actor = ctx.peek_entity(target);
    if (!actor || actor->kind != EntityKind::breeze || !actor->mob().health) return false;
    auto random = own_random(shot);
    yaw = std::fmod(yaw, 360.f) + 170.f + 20.f * random.next_float();
    if (!shot.fireball_family() && yaw > 360.f) yaw -= 360.f;
    keep_random(shot, random);
    auto& v = shot.velocity;
    v = {v.x * -.5, v.y * -.5, v.z * -.5};
    if (!actor->mob().silent)
        projectile_sound(ctx, TraceKind::breeze_deflect, target, actor->position, 1.f);
    return true;
}

std::optional<Contact> nearest_target(RuleContext& ctx, const Entity& arrow, double limit) {
    std::optional<Contact> result;
    const auto margin = arrow_margin(ctx, arrow);
    const auto v = arrow.velocity;
    // The search returns only live cells from loaded columns, in ID
    // order. Account for a body's feet below a high incoming segment.
    const auto path = entity_box(arrow).expand_towards(v.x * limit, v.y * limit, v.z * limit);
    const auto low = contracts::block_of({path.min_x - 1, path.min_y - 2, path.min_z - 1});
    const auto high = contracts::block_of({path.max_x + 1, path.max_y + 1, path.max_z + 1});
    const bool parts = arrow.kind == EntityKind::arrow || arrow.kind == EntityKind::trident ||
                       arrow.kind == EntityKind::small_fireball || arrow.kind == EntityKind::fireball;
    for (auto id : body_candidates(ctx, low, high, parts)) {
        const auto* e = ctx.peek_entity(id);
        if (!e) continue;
        if (arrow.id == id) continue;
        // Fireballs, skulls, wind charges, spit and bullets fly through a stand.
        if (e->kind == EntityKind::armor_stand && arrow.directional_projectile() &&
            ctx.bundle().rules->id == contracts::portal_rules) continue;
        const bool missile = e->kind == EntityKind::shulker_bullet && (parts || arrow.directional_projectile() ||
            arrow.kind == EntityKind::egg || arrow.kind == EntityKind::snowball);
        if (arrow.kind == EntityKind::fishing_bobber ? !fishing_target(*e) : !missile &&
            !e->hanging() && e->kind != EntityKind::end_crystal && !(parts && e->kind == EntityKind::ender_dragon) &&
            !((e->kind == EntityKind::minecart || e->kind == EntityKind::boat) && ctx.bundle().rules->id == contracts::portal_rules) &&
            !animal::accepts_arrow(*e)) continue;
        if (arrow.directional_projectile() && !arrow.fireball().left_owner &&
            arrow.fireball().owner != entity::Uuid{} && arrow.fireball().owner == e->uuid) continue;
        if (arrow.kind == EntityKind::snowball && arrow.snowball().thrown &&
            !arrow.snowball().thrown->left_owner && arrow.snowball().caster != entity::Uuid{} &&
            arrow.snowball().caster == e->uuid) continue;
        if (arrow.kind == EntityKind::splash && arrow.splash().thrown && !arrow.splash().thrown->left_owner &&
            arrow.splash().mob_owner() != entity::Uuid{} && arrow.splash().mob_owner() == e->uuid) continue;
        if (arrow.kind == EntityKind::trident && !arrow.trident().left_owner &&
            arrow.trident().mob_owner != entity::Uuid{} && arrow.trident().mob_owner == e->uuid) continue;
        if (arrow.kind == EntityKind::arrow && arrow.arrow().shot) {
            const auto& shot = *arrow.arrow().shot;
            if (!shot.left_owner && shot.mob && shot.mob_owner() == e->uuid) continue;
            const auto& seen = shot.pierced;
            if (std::ranges::find(seen, id) != seen.end()) continue;
        }
        if (e->kind == EntityKind::ender_dragon) {
            if (!parts || e->dragon().no_ai || e->dragon().health <= 0) continue;
            const auto limbs = dragon_parts(*e);
            for (std::size_t i = 0; i < limbs.size(); ++i) {
                const auto t = arrow_intersection(arrow, limbs[i].box(), margin);
                // The front planes of the head and neck can coincide.
                // The axial shot resolves to the neck in both releases.
                const bool shared = t && i == 1 && *t == limit && result &&
                                    result->animal == id && result->dragon_part == 1;
                if (!t || (*t >= limit && !shared)) continue;
                limit = *t;
                result = Contact{limit, id, {}, static_cast<std::uint8_t>(i + 1)};
            }
            continue;
        }
        const auto fraction = arrow_intersection(arrow, entity_box(*e), margin);
        if (fraction && *fraction < limit) {
            limit = *fraction;
            result = Contact{limit, id};
        }
    }
    if (const auto hit = first_arrow_player(ctx, arrow, limit); hit && hit->fraction > 0 && hit->fraction < limit)
        result = Contact{hit->fraction, {}, hit->player};
    return result;
}

} // namespace projectile

namespace {
// Minecraft Wiki, Egg / Spawning chickens. The stream and the order of
// draws relative to the first laying timer are Circuit replay choices.
void hatch(RuleContext& ctx, const Entity& egg, Vec3 impact, int face_axis) {
    auto random = own_random(egg);
    if (random.next_int(8)) return;
    const unsigned count = random.next_int(32) ? 1U : 4U;
    auto feet = impact;
    constexpr int age = -24000;
    // Body contact centers the newborn on the intersection. At a
    // block face its box instead rests flush against the outside.
    constexpr auto size = *animal::dimensions(contracts::AnimalSpecies::chicken, age);
    feet.y -= size.height / 2;
    if (face_axis == 0) feet.x -= sign(egg.velocity.x) * size.width / 2;
    if (face_axis == 1) feet.y -= sign(egg.velocity.y) * size.height / 2;
    if (face_axis == 2) feet.z -= sign(egg.velocity.z) * size.width / 2;
    if (!contracts::within_border(feet) || !entity_level(ctx, feet.y) ||
        !ctx.chunk_generation(contracts::chunk_of(contracts::block_of(feet))) ||
        !ctx.final_ids() || !ctx.can_spawn_linked(count)) return;
    const auto& thrown = *egg.egg().thrown;
    const auto color = thrown.projectile.item == items::blue_egg ? ChickenVariant::cold :
                       thrown.projectile.item == items::brown_egg ? ChickenVariant::warm : ChickenVariant::temperate;
    const auto heading = thrown.yaw;
    ctx.record(TraceKind::egg_hatched, contracts::block_of(impact), egg.id.value, count, static_cast<unsigned>(color));
    auto state = random.state();
    for (unsigned i = 0; i < count; ++i) {
        Entity chick(EntityKind::chicken);
        chick.position = feet;
        auto& p = chick.animal();
        p.timers = {age, 0, animal::renew_egg_timer(state), false};
        p.activity.origin = animal::BreedOrigin::born;
        p.activity.yaw = heading;
        p.variant = color;
        p.hatched = true;
        const auto child = ctx.spawn_entity(chick);
        record_spawn(ctx, child, *ctx.peek_entity(child));
    }
}

// The level event always names the contact cell. On 1.21.8 the orbs
// start a quarter block outside the face, or back along the incident
// ray for a body. Both releases award points with doMobLoot disabled.
void break_bottle(RuleContext& ctx, const Entity& e, Vec3 impact, std::uint32_t target, int axis) {
    auto at = impact;
    Vec3 outward{};
    if (ctx.bundle().protocol == 772) {
        const auto v = e.velocity;
        if (axis == 0) outward.x = -sign(v.x);
        else if (axis == 1) outward.y = -sign(v.y);
        else if (axis == 2) outward.z = -sign(v.z);
        else {
            const auto length = std::hypot(v.x, v.y, v.z);
            if (length > 0) outward = {-v.x / length, -v.y / length, -v.z / length};
        }
        at = {at.x + 0.25 * outward.x, at.y + 0.25 * outward.y, at.z + 0.25 * outward.z};
    }
    // Circuit replays the two draws from the flight stream. The measured
    // outcomes identify the range and denominations. Seeds remain local.
    auto random = own_random(e);
    const auto first = random.next_int(5);
    const auto amount = 3 + first + random.next_int(5);
    // The split for 3..11 uses only 7, 3 and 1. Check every possible
    // identity before any of the orbs can merge or enter the world.
    const auto count = amount / 7 + (amount % 7) / 3 + (amount % 7) % 3;
    const bool ready = ctx.final_ids() && contracts::within_border(at) &&
                       ctx.chunk_generation(contracts::chunk_of(contracts::block_of(at))) && ctx.can_spawn_linked(count);
    ctx.record(TraceKind::bottle_hit, contracts::block_of(impact), e.id.value, ready ? amount : 0, target);
    if (ready) award_experience(ctx, at, amount, outward);
}

auto& throwable_data(auto& e) {
    if (e.kind == EntityKind::ender_pearl) return e.ender_pearl().thrown;
    if (e.kind == EntityKind::splash) return e.splash().thrown;
    if (e.kind == EntityKind::experience_bottle) return e.experience_bottle().thrown;
    return e.kind == EntityKind::egg ? e.egg().thrown : e.snowball().thrown;
}

void burst(RuleContext& ctx, EntityId id, const Entity& e, Vec3 at, std::uint32_t kind, int face_axis = -1) {
    if (e.kind == EntityKind::ender_pearl) {
        const auto owner = e.ender_pearl().thrown->owner;
        ctx.record(TraceKind::pearl_hit, contracts::block_of(at), id.value, owner.hi, owner.lo);
        // Both versions land at the position before the final segment.
        if (!e.ender_pearl().thrown->ownerless) ctx.land_pearl(owner, e.position, id);
        return;
    }
    if (e.kind == EntityKind::experience_bottle) return break_bottle(ctx, e, at, kind, face_axis);
    const auto egg = e.kind == EntityKind::egg;
    if (egg) hatch(ctx, e, at, face_axis);
    const auto eighths = [](double v) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(8 * v)); };
    const auto pair = [](std::uint32_t hi, std::uint32_t lo) { return (std::uint64_t{hi} << 32) | lo; };
    ctx.record(egg ? TraceKind::egg_hit : TraceKind::snowball_hit, contracts::block_of(at), id.value,
               pair(eighths(at.x), eighths(at.z)), pair(eighths(at.y), kind));
}

void bounce(Entity& e) {
    // Retain the contact point and apply drag and gravity as in flight.
    // Measured headings scatter around the reversed direction. The
    // exact samples are local draws rather than a clock-derived seed.
    auto& shot = *e.arrow().shot;
    auto random = own_random(e);
    shot.yaw += 180.0f + 20.0f * random.next_float() - 10.0f;
    if (shot.yaw > 360.0f) shot.yaw -= 360.0f;
    keep_random(e, random);
    e.velocity = {-0.1 * e.velocity.x, -0.1 * e.velocity.y, -0.1 * e.velocity.z};
}

void clear_piercing(PlayerArrow& shot) {
    shot.pierce = 0;
    shot.pierced.clear();
    shot.pierced_players.clear();
}

// A lethal hit can insert drops and invalidate entity references. Resolve
// the projectile again before continuing the same segment. Each successful
// penetration excludes one more persistent identity from the next search.
enum class Flight { clear, bounced, escaped, removed };

Flight impacts(RuleContext& ctx, EntityId id, Entity& initial, double limit, Vec3& to) {
    auto* current = &initial;
    while (current->arrow().shot) {
        const auto target = nearest_target(ctx, *current, limit);
        if (!target) break;
        const auto t = target->fraction;
        const auto origin = current->position;
        const auto v = current->velocity;
        const Vec3 at{origin.x + t * v.x, origin.y + t * v.y, origin.z + t * v.z};
        if (deflected(ctx, *current, target->animal, current->arrow().shot->yaw)) {
            to = at;
            return Flight::bounced;
        }
        const auto& ammo = *current->arrow().shot;
        vibration::Projectile{current->uuid, ammo.player_owner(), ammo.mob_owner()}.contact(ctx, at);
        const auto damage = roll_arrow_damage(*current);
        if (target->animal.value) {
            const auto action = enderman::projectile(ctx, target->animal);
            if (action != enderman::Dodge::ordinary) {
                to = at;
                if (action == enderman::Dodge::escaped) return Flight::escaped;
                bounce(*ctx.entity(id));
                return Flight::bounced;
            }
        }
        std::optional<bool> special;
        if (target->dragon_part) {
            if (ctx.peek_entity(target->animal)->dragon().perched())
                current->arrow().fire = std::max(20, current->arrow().fire);
            special = damage_dragon(ctx, target->animal, static_cast<float>(damage), target->dragon_part == 1,
                                    DragonImpact::arrow, ammo.player_owner(), id);
        } else if (target->animal.value) {
            const auto* victim = ctx.peek_entity(target->animal);
            if (victim && (victim->kind == EntityKind::minecart || victim->kind == EntityKind::boat)) {
                const auto cause = current->arrow().fire > 0 ? cart::Impact::fire : cart::Impact::ordinary;
                special = cart::damage(ctx, target->animal, static_cast<float>(damage), cause, current);
            } else if (guided::intercept(ctx, target->animal)) special = true;
            else special = hit_decoration(ctx, target->animal, ammo.player_owner());
        }
        const bool accepted = special ? *special : target->animal.value
            ? animal::hit_arrow_animal(ctx, *current, target->animal, at, damage)
            : hit_arrow_player(ctx, *current, target->player, at, damage);
        current = ctx.entity(id);
        if (!current) return Flight::removed;
        if (!accepted) {
            bounce(*current);
            to = at;
            return Flight::bounced;
        }
        arrow_impact_sound(ctx, *current, at);
        auto& shot = *current->arrow().shot;
        if (!shot.piercing() || shot.pierced.size() + shot.pierced_players.size() >= shot.pierce) {
            remove(ctx, id, at, RemovalReason::despawned);
            return Flight::removed;
        }
        if (target->animal.value) shot.pierced.push_back(target->animal);
        else shot.pierced_players.push_back(target->player);
    }
    return Flight::clear;
}

void step_arrow(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    auto& shot = e.arrow().shot;
    if (shot && shot->shake) --shot->shake;
    // The 769 summon starts with Fire:0s. A dry first turn restores
    // the ordinary -1s. Water contact below can set it to zero again.
    if (shot && shot->ownerless) shot->extinguished = false;
    // An arrow inside the collision shape of its cell's block is stuck in it.
    if (const auto cell = contracts::block_of(e.position); !e.arrow().in_ground && ctx.world().contains_y(cell.y)) {
        const auto s = ctx.block(cell);
        std::vector<registry::Box> room;
        if (!s.is_unloaded())
            for (const auto& b : boxes_struck(ctx, cell, s, room)) {
                const auto& p = e.position;
                if (p.x >= cell.x + b.min_x && p.x < cell.x + b.max_x && p.y >= cell.y + b.min_y && p.y < cell.y + b.max_y
                    && p.z >= cell.z + b.min_z && p.z < cell.z + b.max_z) {
                    e.arrow().in_ground = true;
                    // Covering a shot does not count as striking the block.
                    // Only a shot that had already flown starts shaking.
                    if (shot && shot->has_origin) {
                        if (shot->launched) shot->shake = 6;
                        if (ctx.bundle().protocol == 772) e.velocity = {};
                    }
                    break;
                }
            }
    }
    if (e.arrow().in_ground) {
        if (shot && !shot->has_origin && shot->pierce) clear_piercing(*shot);
        const auto& p = e.position;
        if (!touches_blocks(ctx, physics::Aabb{p.x, p.y, p.z, p.x, p.y, p.z}.inflate(0.06, 0.06, 0.06))) {
            // Its block is gone: it falls from the next tick on.
            e.arrow().in_ground = false;
            e.arrow().life = 0;
            if (shot && shot->has_origin) {
                auto random = own_random(e);
                e.velocity.x *= random.next_float() * 0.2f;
                e.velocity.y *= random.next_float() * 0.2f;
                e.velocity.z *= random.next_float() * 0.2f;
                keep_random(e, random);
            }
            return;
        }
        arrow_in_fire(ctx, e.position, e.arrow().fire, true);
        if (shot && shot->has_origin && ctx.bundle().protocol == 769) {
            shot->extinguished = false;
            if (water_at(ctx, entity_box(e)).inside) e.arrow().fire = 0;
        }
        if (e.arrow().fire > 0 && climate::rain_at(ctx, contracts::block_of(e.position)))
            e.arrow().fire = ctx.bundle().protocol == 769 ? -1 : 0;
        if (++e.arrow().life >= arrow_despawn_life) {
            remove(ctx, id, e.position, RemovalReason::despawned);
            return;
        }
        // The potion ages only while embedded and continuously loaded.
        // Life survives a reload. Loaded age can also include flight.
        if (shot && (shot->projectile.item == items::tipped_arrow || shot->projectile.item == items::arrow) &&
            std::min<std::uint32_t>(e.arrow().life, e.tick_count) == potion_lifetime) {
            const auto* data = ctx.data();
            if (data && data->arrow_effects_of) {
                const auto result = data->arrow_effects_of(shot->effect_item());
                // Water or a custom tint alone also fades. A bare tipped
                // item and a completely empty potion patch do not.
                if (result && result->color.has_value()) {
                    ctx.record(TraceKind::arrow_faded, contracts::block_of(e.position), id.value);
                    e.fade_arrow();
                }
            }
        }
        return;
    }
    const bool launch = shot && (shot->has_origin ? !shot->launched : e.tick_count == 1);
    if (shot && shot->has_origin) shot->launched = true;
    if (shot) aim(*shot, e.velocity);
    const auto kind = e.kind;
    const auto shooter = shot ? shot->player_owner() : contracts::PlayerKey{};
    const bool in_water = water_at(ctx, entity_box(e)).inside;
    const auto start = e.position;
    Vec3 to{start.x + e.velocity.x, start.y + e.velocity.y, start.z + e.velocity.z};
    const auto hit = flight_stop(ctx, start, to);
    if (launch)
        vibration::Projectile{e.uuid, shot->player_owner(), shot->mob_owner()}.launch(ctx, hit ? hit->at : to);
    else if (!shot && e.tick_count == 1) vibration::Projectile{e.uuid, {}, {}}.launch(ctx, hit ? hit->at : to); // sensor_sources
    const auto result = impacts(ctx, id, e, hit ? hit->fraction : 1.0, to);
    if (result == Flight::removed) return;
    auto& live = *ctx.entity(id);
    auto& active = live.arrow().shot;
    const bool lava_first = ctx.bundle().rules->lava == contracts::LavaContact::after_move;
    // After the move: fire, lava on 1.21.8, the count, lava on 1.21.4.
    const auto burn = [&](Vec3 at) {
        arrow_in_fire(ctx, at, live.arrow().fire, lava_first);
        if (live.arrow().fire > 0 && active) active->extinguished = false;
        if (live.arrow().fire > 0) --live.arrow().fire;
        if (!lava_first && in_lava(ctx, physics::box_at(at, 0.5, 0.5))) {
            live.arrow().fire = std::max(live.arrow().fire, 300);
            if (active) active->extinguished = false;
        }
        if (live.arrow().fire > 0 && climate::rain_at(ctx, contracts::block_of(at)))
            live.arrow().fire = ctx.bundle().protocol == 769 ? -1 : 0;
        if (active && active->has_origin && ctx.bundle().protocol == 769 &&
            water_at(ctx, physics::box_at(at, 0.5, 0.5)).inside) {
            live.arrow().fire = 0;
            active->extinguished = true;
        }
    };
    if (result == Flight::clear && hit && hit->border) {
        // Both official servers: the arrow rests a tick at the edge and falls
        // back with a tenth of its speed. The heading is not established.
        to = hit->at;
        if (active) bounce(live);
        else live.velocity = {-0.1 * live.velocity.x, -0.1 * live.velocity.y, -0.1 * live.velocity.z};
    } else if (result == Flight::clear && hit) {
        if (active) vibration::Projectile{live.uuid, active->player_owner(), active->mob_owner()}.hit(ctx, hit->block);
        const Vec3 at = embedded_point(hit->at, live.velocity);
        bell::impact(ctx, hit->block, hit->at, hit->axis, live.velocity);
        const bool pot = pottery::fragile(ctx, ctx.block(hit->block));
        live.velocity = {};
        live.arrow().in_ground = true;
        live.arrow().life = 0;
        if (active) {
            clear_piercing(*active);
            active->critical = false;
            active->shake = 7;
            if (!pot) arrow_impact_sound(ctx, live, at);
            if (active->has_origin) {
                active->last_impact = ctx.block(hit->block);
                active->recorded_air = false;
            }
        }
        // The pitch of its impact is the first draw of its own random, sound
        // or not (lift_kinds_b).
        if (ctx.bundle().rules->id == contracts::portal_rules) {
            auto random = own_random(live);
            (void)random.next_float();
            keep_random(live, random);
        }
        const bool burning = live.arrow().fire > 0;
        entity::Uuid archer{};
        if (const auto& shot = live.arrow().shot) {
            const auto owner = shot->player_owner();
            archer = shot->mob ? shot->mob_owner() : entity::Uuid{owner.hi, owner.lo};
        }
        burn(at);
        // A shattering pot can grow the entity store. Reacquire the
        // projectile after drops, before playing the impact sound.
        if (pot) {
            pottery::shatter(ctx, hit->block);
            auto* projectile = ctx.entity(id);
            if (projectile && projectile->arrow().shot) arrow_impact_sound(ctx, *projectile, at);
        } else pottery::shatter(ctx, hit->block);
        moved(ctx, id, start, at);
        if (burning && is_tnt(ctx.block(hit->block))) prime_by_fire(ctx, hit->block, archer);
        else if (burning) camp::ignite(ctx, hit->block, ctx.block(hit->block));
        target_hit(ctx, hit->block, hit->at, hit->axis, true, kind, shooter);
        dripleaf_hit(ctx, hit->block);
        return;
    }
    // A shot that a portal takes away keeps the speed it arrived with.
    if (!travel::leaving(ctx, live, start, to)) {
        double drag = in_water ? static_cast<double>(0.6f) : static_cast<double>(0.99f);
        if (ctx.bundle().rules->id == contracts::portal_rules) {
            // Water slows it before a column lifts it, air only after
            // (inside_blocks_b).
            if (in_water) {
                live.velocity = {live.velocity.x * drag, live.velocity.y * drag, live.velocity.z * drag};
                drag = 1.0;
            }
            lift_in_columns(ctx, start, to, live.velocity, .5, .5, false);
            (void)slide_on_honey(ctx, live, start, to, live.velocity, .5, .5, false);
        }
        live.velocity = {live.velocity.x * drag, live.velocity.y * drag - arrow_gravity, live.velocity.z * drag};
    }
    burn(to);
    // Water it ends the tick in puts it out.
    if (live.arrow().fire > 0 && water_at(ctx, physics::box_at(to, 0.5, 0.5)).inside) live.arrow().fire = 0;
    moved(ctx, id, start, to);
}
} // namespace

void run_arrow(RuleContext& ctx, EntityId id, Entity& e) {
    step_arrow(ctx, id, e);
    // Where it is now, flying or stuck, it presses plates and wooden buttons.
    if (const auto* arrow = ctx.peek_entity(id)) {
        if (const auto& shot = arrow->arrow().shot; shot && !shot->left_owner && (!shot->has_origin || shot->launched)) {
            bool inside{};
            if (shot->mob) {
                const auto* owner = ctx.find_archer(shot->mob_owner());
                inside = owner && entity_box(*arrow).intersects(entity_box(*owner));
            } else if (!shot->ownerless) {
                const auto key = shot->player_owner();
                const auto owner = ctx.presence_of(key);
                inside = owner && entity_box(*arrow).intersects(player::body(owner->position, ctx.player_pose(key)));
            }
            if (!inside) ctx.entity(id)->arrow().shot->left_owner = true;
        }
        entity_inside(ctx, *arrow);
    }
}

void run_firework(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    auto& rocket = e.rocket();
    const auto start = e.position;
    auto pos = start;
    bool collision = false;
    std::optional<BlockPos> obstacle;
    if (rocket.attached) {
        pos = carry_rocket(ctx, e);
    } else {
        if (!rocket.angled) {
            const auto limit = [](double value) { return std::clamp(value, -max_entity_speed, max_entity_speed); };
            // It gains no speed against a wall that stopped it in its last
            // tick, which is one it still leans on (honey_slides).
            double gain = 1.15;
            if (ctx.bundle().rules->id == contracts::portal_rules && e.tick_count > 1 && (e.velocity.x != 0. || e.velocity.z != 0.)) {
                auto ahead = start, unused = e.velocity;
                const Vec3 sideways{e.velocity.x, 0., e.velocity.z};
                (void)move_entity_by(ctx, ahead, unused, sideways, .25, .25, &e);
                if (std::abs(ahead.x - start.x - sideways.x) > 1.e-5 || std::abs(ahead.z - start.z - sideways.z) > 1.e-5) gain = 1.;
            }
            e.velocity = {limit(gain * e.velocity.x), limit(e.velocity.y + .04), limit(gain * e.velocity.z)};
        }
        const auto v = e.velocity;
        const Vec3 end{start.x + v.x, start.y + v.y, start.z + v.z};
        const auto wall = first_block(ctx, start, end, RayPurpose::projectile);
        const auto target = nearest_target(ctx, e, wall ? wall->fraction : 1.);
        auto clipped = v;
        // A rocket keeps its motion even while its box is stopped by a wall.
        e.on_ground = move_entity(ctx, pos, clipped, .25, .25, &e);
        collision = target.has_value() || (wall && rocket.explosions);
        if (wall && !target) {
            // An unstarred rocket can remain against the bell for
            // multiple ticks. The impact precedes its launch sound.
            bell::impact(ctx, wall->block, wall->at, wall->axis, v);
            obstacle = wall->block;
        }
    }
    aim(rocket, e.velocity);
    const bool first = !rocket.life;
    if (!rocket.flight(ctx.bundle().protocol).launched) vibration::Projectile{e.uuid, rocket.owner}.launch(ctx, pos);
    const bool expired = ++rocket.life > rocket.lifetime;
    const bool burst = collision || expired;
    if (rocket.owner == contracts::PlayerKey{}) rocket.left_owner = true;
    if (!rocket.left_owner && !rocket.attached) {
        const auto owner = ctx.presence_of(rocket.owner);
        if (!owner || !physics::box_at(pos, .25, .25).intersects(player::body(owner->position, ctx.player_pose(rocket.owner))))
            rocket.left_owner = true;
    }
    if (rocket.launch) {
        const auto protocol = ctx.bundle().protocol;
        const auto fire = rocket.launch->fire;
        rocket.set_flight(protocol, {static_cast<std::int16_t>(fire > 0 ? fire - 1 : protocol == 769 ? -1 : 0), true});
    }
    moved(ctx, id, start, pos);
    if (obstacle) pottery::shatter(ctx, *obstacle);
    // The explosion can spawn loot. Keep the projectile by value while
    // iterating affected bodies and never retain a mutable world reference.
    if (burst) {
        const auto* live = ctx.peek_entity(id);
        if (!live) return;
        const Entity snapshot = *live;
        const auto owner = snapshot.rocket().owner;
        vibration::offer(ctx, {vibration::Event::explode, pos, {owner.hi, owner.lo}});
        projectile_sound(ctx, TraceKind::firework_burst, id, pos, 1.f);
        if (snapshot.rocket().explosions) explode_firework(ctx, snapshot);
    }
    if (first) projectile_sound(ctx, TraceKind::firework_launch, id, pos, 1.f);
    if (burst) remove(ctx, id, pos, RemovalReason::despawned);
}
void run_throwable(RuleContext& ctx, EntityId id, Entity& e) {
    const bool pearl = e.kind == EntityKind::ender_pearl;
    if (pearl && !e.ender_pearl().thrown->ownerless) {
        const auto* inv = ctx.peek_player(e.ender_pearl().thrown->owner);
        if (inv && inv->avatar && inv->avatar->living.dead && ctx.game_rule("enderPearlsVanishOnDeath")) {
            remove(ctx, id, e.position, RemovalReason::despawned);
            return;
        }
    }
    const bool bottle = e.kind == EntityKind::experience_bottle;
    const bool splash = e.kind == EntityKind::splash;
    ++e.tick_count;
    const bool in_water = pearl ? e.ender_pearl().in_water :
                          splash ? e.splash().in_water :
                          bottle ? e.experience_bottle().in_water : water_at(ctx, entity_box(e)).inside;
    const double drag = in_water ? static_cast<double>(0.8f) : static_cast<double>(0.99f);
    const double gravity = splash ? 0.05 : bottle ? bottle_gravity : snowball_gravity;
    e.velocity = {e.velocity.x * drag, (e.velocity.y - gravity) * drag, e.velocity.z * drag};
    const auto start = e.position;
    const Vec3 to{start.x + e.velocity.x, start.y + e.velocity.y, start.z + e.velocity.z};
    const auto hit = flight_stop(ctx, start, to);
    auto& thrown = throwable_data(e);
    const auto caster = e.throwable_caster();
    const auto kind = e.kind;
    const auto thrower = thrown ? thrown->owner : contracts::PlayerKey{};
    const bool mob = caster != entity::Uuid{};
    if (!thrown && e.tick_count == 1) vibration::Projectile{e.uuid, {}, {}}.launch(ctx, hit ? hit->at : to); // sensor_works
    if (thrown) {
        const bool tracked = mob || (splash && e.splash().lingering);
        if ((thrown->ownerless || tracked) ? !thrown->launched : e.tick_count == 1)
            vibration::Projectile{e.uuid, thrown->owner, caster}.launch(ctx, hit ? hit->at : to);
        if (tracked) {
            thrown->launched = true;
            thrown->extinguished = false;
        }
        // An explicit unowned throw has no launch body to exclude. The
        // history is visible even when the very first segment hits.
        if (thrown->ownerless) {
            thrown->launched = thrown->left_owner = true;
            thrown->extinguished = false;
        }
        if (const auto target = nearest_target(ctx, e, hit ? hit->fraction : 1.0)) {
            const auto t = target->fraction;
            const Vec3 at{start.x + t * e.velocity.x, start.y + t * e.velocity.y, start.z + t * e.velocity.z};
            if (deflected(ctx, e, target->animal, thrown->yaw)) {
                moved(ctx, id, start, at);
                return;
            }
            vibration::Projectile{e.uuid, thrown->owner, caster}.contact(ctx, at);
            if (splash) {
                break_splash(ctx, e, at, target->animal, target->player, nullptr);
            } else {
                if (target->animal.value && !bottle) {
                    const auto* victim = ctx.peek_entity(target->animal);
                    if (victim && (victim->kind == EntityKind::minecart || victim->kind == EntityKind::boat))
                        cart::damage(ctx, target->animal, 0.f, cart::Impact::ordinary);
                    else if (!guided::intercept(ctx, target->animal) &&
                             !hit_decoration(ctx, target->animal, thrown->owner).has_value() &&
                             enderman::projectile(ctx, target->animal) == enderman::Dodge::ordinary)
                        animal::hit_snowball_animal(ctx, e, target->animal, at);
                }
                const auto* live = ctx.peek_entity(id);
                if (!live) return;
                burst(ctx, id, *live, at, target->animal.value ? 1 : 2);
            }
            remove(ctx, id, at, RemovalReason::despawned);
            return;
        }
    }
    if (hit) {
        if (thrown && !hit->border) vibration::Projectile{e.uuid, thrown->owner, caster}.hit(ctx, hit->block);
        if (!hit->border) bell::impact(ctx, hit->block, hit->at, hit->axis, e.velocity);
        if (splash) break_splash(ctx, e, hit->at, {}, {}, &*hit);
        else if (const bool report = thrown.has_value(); !pearl && !bottle && !hit->border && pottery::shatter(ctx, hit->block)) {
            if (report) burst(ctx, id, *ctx.entity(id), hit->at, 0, hit->axis);
        } else if (thrown) burst(ctx, id, e, hit->at, 0, hit->axis);
        moved(ctx, id, start, hit->at);
        if (!hit->border) {
            target_hit(ctx, hit->block, hit->at, hit->axis, false, kind, thrower);
            dripleaf_hit(ctx, hit->block);
        }
        remove(ctx, id, hit->at, RemovalReason::despawned);
        return;
    }
    // An impact inherits the previous yaw. A surviving projectile turns
    // after this tick's gravity and drag.
    if (thrown) aim(*thrown, e.velocity);
    moved(ctx, id, start, to);
    if (const auto* ball = ctx.peek_entity(id)) {
        const auto& shot = throwable_data(*ball);
        if (shot && !shot->left_owner && mob) {
            const auto* shooter = ctx.find_leash_holder(caster);
            if (!shooter || !entity_box(*ball).intersects(entity_box(*shooter)))
                throwable_data(*ctx.entity(id))->left_owner = true;
        } else if (shot && !shot->left_owner) {
            const auto owner = ctx.presence_of(shot->owner);
            if (!owner || !entity_box(*ball).intersects(player::body(owner->position, ctx.player_pose(shot->owner))))
                throwable_data(*ctx.entity(id))->left_owner = true;
        }
        if (splash) ctx.entity(id)->splash().in_water = water_at(ctx, entity_box(*ball)).inside;
        if (bottle) ctx.entity(id)->experience_bottle().in_water = water_at(ctx, entity_box(*ball)).inside;
        entity_inside(ctx, *ball);
        if (pearl) {
            auto* live = ctx.entity(id);
            if (!live) return;
            auto& flight = live->ender_pearl();
            flight.in_water = water_at(ctx, entity_box(*live)).inside;
            const auto column = contracts::chunk_of(contracts::block_of(live->position));
            const bool entered = column != contracts::chunk_of(contracts::block_of(start));
            if (entered) flight.ticket_delay = 0;
            else if (flight.ticket_delay) --flight.ticket_delay;
            if (!flight.thrown->ownerless && !flight.ticket_delay) {
                // The owner may be in another level. The ticket belongs
                // to the pearl's level and stays behind after departure.
                const auto* inv = ctx.peek_player(flight.thrown->owner);
                if (inv && inv->avatar && ctx.hold_pearl(column))
                    ctx.entity(id)->ender_pearl().ticket_delay =
                        entered ? EnderPearlPayload::renew_after_entry : EnderPearlPayload::renew_after;
            }
        }
    }
}

} // namespace circuit::gameplay::detail
