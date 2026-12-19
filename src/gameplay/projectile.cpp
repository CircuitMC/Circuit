// SPDX-License-Identifier: AGPL-3.0-only
#include "block_ray.hpp"
#include "splash_contact.hpp"
#include "arrow_target.hpp"
#include "animal_internal.hpp"
#include "cow_breeding.hpp"
#include "entity_bearing.hpp"
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/items.hpp>
#include "internal.hpp"
#include <circuit/gameplay/physics.hpp>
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
constexpr double arrow_gravity = 0.05;
constexpr double snowball_gravity = 0.03;
constexpr double bottle_gravity = 0.07;
constexpr double inset = static_cast<double>(0.05f);
constexpr std::int32_t arrow_despawn_life = 1200;
constexpr std::int32_t potion_lifetime = 600;

double sign(double v) { return v > 0.0 ? 1.0 : v < 0.0 ? -1.0 : 0.0; }

void moved(RuleContext& ctx, EntityId id, Vec3 start, Vec3 to) {
    if (to == start) return;
    const auto from = contracts::chunk_of(contracts::block_of(start));
    const auto chunk = contracts::chunk_of(contracts::block_of(to));
    if (from != chunk)
        ctx.record(TraceKind::entity_changed_chunk, contracts::block_of(to), id.value, contracts::pack_chunk(from), contracts::pack_chunk(chunk));
    ctx.relocate_entity(id, to);
}

void remove(RuleContext& ctx, EntityId id, Vec3 at, RemovalReason reason) {
    ctx.record(TraceKind::entity_removed, contracts::block_of(at), id.value, static_cast<std::uint64_t>(reason));
    ctx.remove_entity(id);
}

// Whether any block's collision shape meets the box.
bool touches_blocks(RuleContext& ctx, const physics::Aabb& box) {
    const auto& release = ctx.bundle().schema.content_release;
    for (auto x = static_cast<std::int32_t>(std::floor(box.min_x)); x <= static_cast<std::int32_t>(std::floor(box.max_x)); ++x)
        for (auto y = static_cast<std::int32_t>(std::floor(box.min_y)); y <= static_cast<std::int32_t>(std::floor(box.max_y)); ++y)
            for (auto z = static_cast<std::int32_t>(std::floor(box.min_z)); z <= static_cast<std::int32_t>(std::floor(box.max_z)); ++z) {
                if (!ctx.world().contains_y(y)) continue;
                const auto s = ctx.block({x, y, z});
                if (s.is_unloaded()) return true;
                for (const auto& b : physics::collision_boxes(s, release))
                    if (physics::Aabb{x + b.min_x, y + b.min_y, z + b.min_z, x + b.max_x, y + b.max_y, z + b.max_z}.intersects(box)) return true;
            }
    return false;
}
} // namespace

namespace {
// Fire and lava an arrow's box reaches at `at`: at least 160 and 300 ticks
// of fire; lava only `with_lava`.
void arrow_in_fire(RuleContext& ctx, Vec3 at, std::int32_t& fire, bool with_lava) {
    const auto box = physics::box_at(at, 0.5, 0.5);
    if (fire_contact(ctx, box) >= 0) fire = std::max(fire, 160);
    if (with_lava && in_lava(ctx, box)) fire = std::max(fire, 300);
}

// The owner's launch direction is already in the shot. During flight
// the arrow turns one fifth of the remaining angle, along the short arc.
void aim(auto& shot, Vec3 velocity) {
    const auto horizontal = std::hypot(velocity.x, velocity.z);
    if (horizontal == 0 && velocity.y == 0) return;
    const auto yaw = arrow_angle(velocity.z, velocity.x);
    const auto pitch = arrow_angle(horizontal, velocity.y);
    while (yaw - shot.yaw < -180.f) shot.yaw -= 360.f;
    while (yaw - shot.yaw >= 180.f) shot.yaw += 360.f;
    shot.yaw += (yaw - shot.yaw) * 0.2f;
    shot.pitch += (pitch - shot.pitch) * 0.2f;
}

struct Contact {
    double fraction;
    EntityId animal{};
    contracts::PlayerKey player{};
};

std::optional<Contact> nearest_target(RuleContext& ctx, const Entity& arrow, double limit) {
    std::optional<Contact> result;
    const auto margin = arrow_margin(ctx, arrow);
    const auto v = arrow.velocity;
    // The search returns only live cells from loaded columns, in ID
    // order. Account for a body's feet below a high incoming segment.
    const auto path = entity_box(arrow).expand_towards(v.x * limit, v.y * limit, v.z * limit);
    const auto low = contracts::block_of({path.min_x - 1, path.min_y - 2, path.min_z - 1});
    const auto high = contracts::block_of({path.max_x + 1, path.max_y + 1, path.max_z + 1});
    for (auto id : ctx.entities_in_cells(low, high)) {
        const auto* e = ctx.peek_entity(id);
        if (!e || !animal::accepts_arrow(*e)) continue;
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
    if (!contracts::within_border(feet) || !ctx.world().contains_position_y(feet.y) ||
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
        ctx.land_pearl(owner, e.position, id);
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

void step_arrow(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    auto& shot = e.arrow().shot;
    if (shot && shot->shake) --shot->shake;
    // An arrow inside the collision shape of its cell's block is stuck in it.
    if (const auto cell = contracts::block_of(e.position); !e.arrow().in_ground && ctx.world().contains_y(cell.y)) {
        const auto s = ctx.block(cell);
        if (!s.is_unloaded())
            for (const auto& b : physics::collision_boxes(s, ctx.bundle().schema.content_release)) {
                const auto& p = e.position;
                if (p.x >= cell.x + b.min_x && p.x < cell.x + b.max_x && p.y >= cell.y + b.min_y && p.y < cell.y + b.max_y
                    && p.z >= cell.z + b.min_z && p.z < cell.z + b.max_z)
                    e.arrow().in_ground = true;
            }
    }
    if (e.arrow().in_ground) {
        const auto& p = e.position;
        if (!touches_blocks(ctx, physics::Aabb{p.x, p.y, p.z, p.x, p.y, p.z}.inflate(0.06, 0.06, 0.06))) {
            // Its block is gone: it falls from the next tick on.
            e.arrow().in_ground = false;
            e.arrow().life = 0;
            return;
        }
        arrow_in_fire(ctx, e.position, e.arrow().fire, true);
        if (++e.arrow().life >= arrow_despawn_life) {
            remove(ctx, id, e.position, RemovalReason::despawned);
            return;
        }
        // The potion ages only while embedded and continuously loaded.
        // Life survives a reload. Loaded age can also include flight.
        if (shot && shot->projectile.item == items::tipped_arrow &&
            std::min<std::uint32_t>(e.arrow().life, e.tick_count) == potion_lifetime) {
            const auto* data = ctx.data();
            if (data && data->arrow_effects_of) {
                const auto result = data->arrow_effects_of(shot->projectile);
                // Water or a custom tint alone also fades. A bare tipped
                // item and a completely empty potion patch do not.
                if (result && result->color.has_value()) {
                    ctx.record(TraceKind::arrow_faded, contracts::block_of(e.position), id.value);
                    shot->projectile = {};
                }
            }
        }
        return;
    }
    if (shot) aim(*shot, e.velocity);
    const bool in_water = water_at(ctx, entity_box(e)).inside;
    const bool lava_first = ctx.bundle().rules->lava == contracts::LavaContact::after_move;
    // After the move: fire, lava on 1.21.8, the count, lava on 1.21.4.
    const auto burn = [&](Vec3 at) {
        arrow_in_fire(ctx, at, e.arrow().fire, lava_first);
        if (e.arrow().fire > 0) --e.arrow().fire;
        if (!lava_first && in_lava(ctx, physics::box_at(at, 0.5, 0.5))) e.arrow().fire = std::max(e.arrow().fire, 300);
    };
    const auto start = e.position;
    Vec3 to{start.x + e.velocity.x, start.y + e.velocity.y, start.z + e.velocity.z};
    const auto hit = first_block(ctx, start, to, RayPurpose::projectile);
    const auto target = shot ? nearest_target(ctx, e, hit ? hit->fraction : 1.0) : std::nullopt;
    if (target) {
        const auto t = target->fraction;
        const Vec3 at{start.x + t * e.velocity.x, start.y + t * e.velocity.y, start.z + t * e.velocity.z};
        const auto damage = roll_arrow_damage(e);
        const bool accepted = target->animal.value
            ? animal::hit_arrow_animal(ctx, e, target->animal, at, damage)
            : hit_arrow_player(ctx, e, target->player, at, damage);
        if (accepted) {
            // Lethal hits may have spawned drops. Resolve the arrow again.
            if (const auto* live = ctx.peek_entity(id)) arrow_impact_sound(ctx, *live, at);
            remove(ctx, id, at, RemovalReason::despawned);
            return;
        }
        bounce(e);
        to = at;
    } else if (hit) {
        const Vec3 at{hit->at.x - sign(e.velocity.x) * inset, hit->at.y - sign(e.velocity.y) * inset, hit->at.z - sign(e.velocity.z) * inset};
        e.velocity = {};
        e.arrow().in_ground = true;
        e.arrow().life = 0;
        if (shot) {
            shot->critical = false;
            shot->shake = 7;
            arrow_impact_sound(ctx, e, at);
        }
        const bool burning = e.arrow().fire > 0;
        burn(at);
        moved(ctx, id, start, at);
        if (burning && is_tnt(ctx.block(hit->block))) prime_by_fire(ctx, hit->block);
        target_hit(ctx, hit->block, hit->at, hit->axis, true);
        dripleaf_hit(ctx, hit->block);
        return;
    }
    const double drag = in_water ? static_cast<double>(0.6f) : static_cast<double>(0.99f);
    e.velocity = {e.velocity.x * drag, e.velocity.y * drag - arrow_gravity, e.velocity.z * drag};
    burn(to);
    // Water it ends the tick in puts it out.
    if (e.arrow().fire > 0 && water_at(ctx, physics::box_at(to, 0.5, 0.5)).inside) e.arrow().fire = 0;
    moved(ctx, id, start, to);
}
} // namespace

void run_arrow(RuleContext& ctx, EntityId id, Entity& e) {
    step_arrow(ctx, id, e);
    // Where it is now, flying or stuck, it presses plates and wooden buttons.
    if (const auto* arrow = ctx.peek_entity(id)) {
        if (const auto& shot = arrow->arrow().shot; shot && !shot->left_owner) {
            const auto owner = ctx.presence_of(shot->owner);
            if (!owner || !entity_box(*arrow).intersects(player::body(owner->position, ctx.player_pose(shot->owner))))
                ctx.entity(id)->arrow().shot->left_owner = true;
        }
        entity_inside(ctx, *arrow);
    }
}

void run_throwable(RuleContext& ctx, EntityId id, Entity& e) {
    const bool pearl = e.kind == EntityKind::ender_pearl;
    if (pearl) {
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
    const auto hit = first_block(ctx, start, to, RayPurpose::projectile);
    auto& thrown = throwable_data(e);
    if (thrown) {
        if (const auto target = nearest_target(ctx, e, hit ? hit->fraction : 1.0)) {
            const auto t = target->fraction;
            const Vec3 at{start.x + t * e.velocity.x, start.y + t * e.velocity.y, start.z + t * e.velocity.z};
            if (splash) {
                break_splash(ctx, e, at, target->animal, target->player, nullptr);
            } else {
                if (target->animal.value && !bottle) animal::hit_snowball_animal(ctx, e, target->animal, at);
                burst(ctx, id, e, at, target->animal.value ? 1 : 2);
            }
            remove(ctx, id, at, RemovalReason::despawned);
            return;
        }
    }
    if (hit) {
        if (splash) break_splash(ctx, e, hit->at, {}, {}, &*hit);
        else if (thrown) burst(ctx, id, e, hit->at, 0, hit->axis);
        moved(ctx, id, start, hit->at);
        target_hit(ctx, hit->block, hit->at, hit->axis, false);
        dripleaf_hit(ctx, hit->block);
        remove(ctx, id, hit->at, RemovalReason::despawned);
        return;
    }
    // An impact inherits the previous yaw. A surviving projectile turns
    // after this tick's gravity and drag.
    if (thrown) aim(*thrown, e.velocity);
    moved(ctx, id, start, to);
    if (const auto* ball = ctx.peek_entity(id)) {
        const auto& shot = throwable_data(*ball);
        if (shot && !shot->left_owner) {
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
            if (column != contracts::chunk_of(contracts::block_of(start))) flight.ticket_delay = 0;
            else if (flight.ticket_delay) --flight.ticket_delay;
            if (!flight.ticket_delay) {
                // The owner may be in another level. The ticket belongs
                // to the pearl's level and stays behind after departure.
                const auto* inv = ctx.peek_player(flight.thrown->owner);
                if (inv && inv->avatar && ctx.hold_pearl(column))
                    ctx.entity(id)->ender_pearl().ticket_delay = EnderPearlPayload::renew_after;
            }
        }
    }
}

} // namespace circuit::gameplay::detail
