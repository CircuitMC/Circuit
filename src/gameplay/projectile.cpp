// SPDX-License-Identifier: AGPL-3.0-only
#include "block_ray.hpp"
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
constexpr double inset = static_cast<double>(0.05f);
constexpr std::int32_t arrow_despawn_life = 1200;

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

void step_arrow(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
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
        if (++e.arrow().life >= arrow_despawn_life) remove(ctx, id, e.position, RemovalReason::despawned);
        return;
    }
    const bool in_water = water_at(ctx, entity_box(e)).inside;
    const bool lava_first = ctx.bundle().rules->lava == contracts::LavaContact::after_move;
    // After the move: fire, lava on 1.21.8, the count, lava on 1.21.4.
    const auto burn = [&](Vec3 at) {
        arrow_in_fire(ctx, at, e.arrow().fire, lava_first);
        if (e.arrow().fire > 0) --e.arrow().fire;
        if (!lava_first && in_lava(ctx, physics::box_at(at, 0.5, 0.5))) e.arrow().fire = std::max(e.arrow().fire, 300);
    };
    const auto start = e.position;
    const Vec3 to{start.x + e.velocity.x, start.y + e.velocity.y, start.z + e.velocity.z};
    if (const auto hit = first_block(ctx, start, to, RayPurpose::projectile)) {
        const Vec3 at{hit->at.x - sign(e.velocity.x) * inset, hit->at.y - sign(e.velocity.y) * inset, hit->at.z - sign(e.velocity.z) * inset};
        e.velocity = {};
        e.arrow().in_ground = true;
        e.arrow().life = 0;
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
    if (const auto* arrow = ctx.peek_entity(id)) entity_inside(ctx, *arrow);
}

void run_snowball(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    const bool in_water = water_at(ctx, entity_box(e)).inside;
    const double drag = in_water ? static_cast<double>(0.8f) : static_cast<double>(0.99f);
    e.velocity = {e.velocity.x * drag, (e.velocity.y - snowball_gravity) * drag, e.velocity.z * drag};
    const auto start = e.position;
    const Vec3 to{start.x + e.velocity.x, start.y + e.velocity.y, start.z + e.velocity.z};
    if (const auto hit = first_block(ctx, start, to, RayPurpose::projectile)) {
        moved(ctx, id, start, hit->at);
        target_hit(ctx, hit->block, hit->at, hit->axis, false);
        dripleaf_hit(ctx, hit->block);
        remove(ctx, id, hit->at, RemovalReason::despawned);
        return;
    }
    moved(ctx, id, start, to);
    if (const auto* ball = ctx.peek_entity(id)) entity_inside(ctx, *ball);
}

} // namespace circuit::gameplay::detail
