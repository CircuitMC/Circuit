// SPDX-License-Identifier: AGPL-3.0-only
#include "rider_stack.hpp"
#include "boat.hpp"
#include "internal.hpp"
#include "block_path.hpp"
#include "cart_motion.hpp"
#include "command_tick.hpp"
#include "passive_spawn.hpp"
#include "statistics.hpp"
#include "piston_motion.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/gameplay/sky.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>

// Minecarts off rails and boats without riders, as both official servers
// move them (checked against their traces; minecraft.wiki "Minecart",
// "Boat").
//
// A minecart falls by 0.04 (0.005 in water), keeps its horizontal speed
// within 0.4 a tick (0.2 in water), loses half its velocity if it stood on
// the ground, moves, and loses 5% of its velocity unless it lands. Water
// counts as the minecart's last tick ended (not in its first tick).
//
// A boat is pushed by currents, then it is in one of four states, judged
// from where it is: under water (its top below the surface), in water (its
// bottom below the surface of the water under it), on land (blocks under
// it), or in the air. A boat that comes out of the air into water stands on
// the surface (0.101 above the water's top less its height) without
// vertical speed. Otherwise it falls by 0.04 and keeps 90% of its
// horizontal speed (45% under water; on land the average slipperiness of
// the blocks under it); in water it rises in proportion to how deep it
// lies (0.04 / 0.65 for each of its heights) and keeps 75% of its vertical
// speed; under water it rises by 0.01 and keeps 75%. Then it moves.
namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;
constexpr double boat_width = 1.375;
constexpr double boat_height = 0.5625;
constexpr double boat_gravity = 0.04;
// Balance gravity at 65% immersion. The rounded ratio is one ULP below
// 4.0 / 65.0, observable at tick 7 of boat_motion on both versions.
constexpr double boat_lift = boat_gravity / 0.65;

double cell(double v) { return std::floor(v); }

// A bubble column or a waterlogged block carries a source. Its registry
// state bits describe the block and cannot be read as a water level.
BlockState boat_fluid(BlockState s) {
    if (!s.is(BlockType::water) && holds_water_fluid(s)) return blocks::water_source();
    return s;
}

// The top of the water at a cell, in single precision as both official
// servers add it: the cell's height plus its water's.
float water_top(RuleContext& ctx, BlockPos p, BlockState s) {
    return static_cast<float>(p.y) + fluid_height(s, boat_fluid(ctx.block(p.relative(Direction::up))));
}

enum class BoatStatus : std::uint8_t { in_water = 1, under_water = 2, under_flowing_water = 3, on_land = 4, in_air = 5 };

// The average slipperiness of the blocks whose shape meets the layer just
// under the box; 0 when there are none.
float ground_friction(RuleContext& ctx, const physics::Aabb& box) {
    const physics::Aabb under{box.min_x, box.min_y - 0.001, box.min_z, box.max_x, box.min_y, box.max_z};
    float sum = 0.0f;
    int count = 0;
    for (auto x = static_cast<std::int32_t>(cell(under.min_x)); x <= static_cast<std::int32_t>(cell(under.max_x)); ++x)
        for (auto z = static_cast<std::int32_t>(cell(under.min_z)); z <= static_cast<std::int32_t>(cell(under.max_z)); ++z)
            for (auto y = static_cast<std::int32_t>(cell(under.min_y)); y <= static_cast<std::int32_t>(cell(under.max_y)); ++y) {
                if (!ctx.world().contains_y(y)) continue;
                const auto s = ctx.block({x, y, z});
                if (s.is_unloaded()) continue;
                bool meets = false;
                // A block on the move counts where it is (push_over_edges).
                std::vector<registry::Box> room;
                for (const auto& b : detail::boxes_struck(ctx, {x, y, z}, s, room))
                    if (physics::Aabb{x + b.min_x, y + b.min_y, z + b.min_z, x + b.max_x, y + b.max_y, z + b.max_z}.intersects(under)) meets = true;
                if (!meets) continue;
                sum += slipperiness(s);
                ++count;
            }
    return count == 0 ? 0.0f : sum / static_cast<float>(count);
}

// The surface of the water the box's bottom is in, if it is below it.
std::optional<float> water_level(RuleContext& ctx, const physics::Aabb& box) {
    std::optional<float> level;
    const auto y0 = static_cast<std::int32_t>(cell(box.min_y));
    const auto y1 = static_cast<std::int32_t>(std::ceil(box.min_y + 0.001));
    for (auto x = static_cast<std::int32_t>(cell(box.min_x)); x < static_cast<std::int32_t>(std::ceil(box.max_x)); ++x)
        for (auto z = static_cast<std::int32_t>(cell(box.min_z)); z < static_cast<std::int32_t>(std::ceil(box.max_z)); ++z)
            for (auto y = y0; y < y1; ++y) {
                if (!ctx.world().contains_y(y)) continue;
                const BlockPos p{x, y, z};
                const auto s = boat_fluid(ctx.block(p));
                if (!s.is(BlockType::water)) continue;
                const auto top = water_top(ctx, p, s);
                level = std::max(level.value_or(top), top);
            }
    if (level && box.min_y < static_cast<double>(*level)) return level;
    return std::nullopt;
}

// Whether water covers the box's top: under water (flowing water if any of
// it flows).
std::optional<BoatStatus> submerged(RuleContext& ctx, const physics::Aabb& box) {
    const double top = box.max_y + 0.001;
    const auto y0 = static_cast<std::int32_t>(cell(box.max_y));
    const auto y1 = static_cast<std::int32_t>(std::ceil(top));
    std::optional<BoatStatus> out;
    for (auto x = static_cast<std::int32_t>(cell(box.min_x)); x < static_cast<std::int32_t>(std::ceil(box.max_x)); ++x)
        for (auto z = static_cast<std::int32_t>(cell(box.min_z)); z < static_cast<std::int32_t>(std::ceil(box.max_z)); ++z)
            for (auto y = y0; y < y1; ++y) {
                if (!ctx.world().contains_y(y)) continue;
                const BlockPos p{x, y, z};
                const auto s = boat_fluid(ctx.block(p));
                if (!s.is(BlockType::water) || top >= static_cast<double>(water_top(ctx, p, s))) continue;
                if (s.level() != 0 || s.flag()) return BoatStatus::under_flowing_water;
                out = BoatStatus::under_water;
            }
    return out;
}

// The surface above the box: from the layer of its top, the first layer
// not full of water, at its water's height.
double surface_above(RuleContext& ctx, const physics::Aabb& box, double last_dy) {
    const auto y0 = static_cast<std::int32_t>(cell(box.max_y));
    const auto y1 = static_cast<std::int32_t>(std::ceil(box.max_y - last_dy));
    for (auto y = y0; y < y1; ++y) {
        float most = 0.0f;
        bool full = false;
        for (auto x = static_cast<std::int32_t>(cell(box.min_x)); x < static_cast<std::int32_t>(std::ceil(box.max_x)) && !full; ++x)
            for (auto z = static_cast<std::int32_t>(cell(box.min_z)); z < static_cast<std::int32_t>(std::ceil(box.max_z)) && !full; ++z) {
                const BlockPos p{x, y, z};
                if (!ctx.world().contains_y(y)) continue;
                const auto s = boat_fluid(ctx.block(p));
                if (!s.is(BlockType::water)) continue;
                most = std::max(most, fluid_height(s, boat_fluid(ctx.block(p.relative(Direction::up)))));
                full = most >= 1.0f;
            }
        if (!full) return static_cast<double>(static_cast<float>(y) + most);
    }
    return static_cast<double>(static_cast<float>(y1 + 1));
}

// The two passes can encounter a column at different points along the
// move. Apply its speed limit when encountered, once per cell per pass.
void submerged_columns(RuleContext& ctx, Vec3 from, Vec3 to, double& speed) {
    const auto touch = [&](BlockPos p, BlockState s) {
        if (!is_bubble_column(s) || ctx.block(p.relative(Direction::up)).is_air()) return;
        speed = bubble_drags(s) ? std::max(-0.3, speed - 0.03) : std::min(0.7, speed + 0.06);
    };
    cells_moved_through(ctx, from, to, boat_width, boat_height, touch);
    cells_reached(ctx, from, to, boat_width, boat_height, touch);
}

// Nothing slows a creature without a mind that is pushed for a long time (long_push).
// It keeps the greatest speed that a world can hold. Before v15 carts pushed
// together could pass it, mostly only until the drag of the same tick.
void set_speed(const RuleContext& ctx, Entity& e, Vec3 v) {
    if (ctx.bundle().rules->id != contracts::portal_rules || valid_velocity(v)) e.velocity = v;
}

// What pushing apart does to two bodies: see push_apart.
void push_other(RuleContext& ctx, EntityId id, EntityId other_id) {
    const auto* self = ctx.peek_entity(id);
    const auto* other = ctx.peek_entity(other_id);
    double dx = other->position.x - self->position.x, dz = other->position.z - self->position.z;
    double d = std::max(std::abs(dx), std::abs(dz));
    if (d < static_cast<double>(0.01f)) return;
    d = std::sqrt(d);
    dx /= d;
    dz /= d;
    const double scale = std::min(1.0, 1.0 / d);
    dx = dx * scale * static_cast<double>(0.05f);
    dz = dz * scale * static_cast<double>(0.05f);
    // What carries somebody pushes but is not pushed (boat_seats).
    const auto carries = [&](const Entity& e) {
        return ctx.bundle().rules->id == contracts::portal_rules && e.is_vehicle() && e.vehicle_ride().read().seats[0].occupied();
    };
    auto* me = ctx.entity(id);
    if (!carries(*me)) set_speed(ctx, *me, {me->velocity.x - dx, me->velocity.y, me->velocity.z - dz});
    auto* them = ctx.entity(other_id);
    if (!carries(*them)) set_speed(ctx, *them, {them->velocity.x + dx, them->velocity.y, them->velocity.z + dz});
}

// A boat pushes the boats and minecarts its box (0.2 wider on each side,
// 0.01 lower at both ends) meets apart: each takes 0.05 (in single
// precision) along the horizontal direction between them, scaled down by
// the square root of their distance when it is beyond one block (the
// larger of the two axes' distances; none below 0.01). Another boat only
// when its bottom is below this one's top, a minecart only when its bottom
// is no higher than this one's.
void push_apart(RuleContext& ctx, EntityId id, bool underwater) {
    const auto* self = ctx.peek_entity(id);
    const auto box = entity_box(*self);
    const physics::Aabb reach{box.min_x - 0.2, box.min_y + 0.01, box.min_z - 0.2, box.max_x + 0.2, box.max_y - 0.01, box.max_z + 0.2};
    for (const auto other_id : all_in_section_order(ctx, entities_intersecting(ctx, reach))) {
        if (other_id == id) continue;
        const auto* other = ctx.peek_entity(other_id);
        if (!other) continue;
        if (other->kind != EntityKind::boat && other->kind != EntityKind::minecart) {
            // A creature takes a seat, or is pushed away as a cart is
            // (boats_meet, boat_seats).
            if (ctx.bundle().rules->id != contracts::portal_rules || !boats::pushable(*other) || ctx.vehicle_of(other_id).value ||
                boats::pick_up(ctx, id, other_id, underwater)) continue;
        }
        const auto theirs = entity_box(*other);
        if (other->kind == EntityKind::boat ? !(theirs.min_y < box.max_y) : !(theirs.min_y <= box.min_y)) continue;
        push_other(ctx, id, other_id);
        self = ctx.peek_entity(id);
    }
}

void relocate(RuleContext& ctx, EntityId id, Vec3 start, Vec3 to) {
    if (to == start) return;
    const auto from = contracts::chunk_of(contracts::block_of(start));
    const auto chunk = contracts::chunk_of(contracts::block_of(to));
    if (from != chunk)
        ctx.record(TraceKind::entity_changed_chunk, contracts::block_of(to), id.value, contracts::pack_chunk(from), contracts::pack_chunk(chunk));
    ctx.relocate_entity(id, to);
}
} // namespace

namespace {
using blocks::RailShape;

using cart::exits;

double horizontal(Vec3 v) { return std::sqrt(v.x * v.x + v.z * v.z); }

// The rail at a position: in its cell or the cell below.
std::optional<BlockPos> rail_under(RuleContext& ctx, Vec3 p) {
    BlockPos cell_pos{static_cast<std::int32_t>(cell(p.x)), static_cast<std::int32_t>(cell(p.y)), static_cast<std::int32_t>(cell(p.z))};
    if (ctx.block(cell_pos.relative(Direction::down)).is(BlockType::rail)) cell_pos = cell_pos.relative(Direction::down);
    return ctx.block(cell_pos).is(BlockType::rail) ? std::optional(cell_pos) : std::nullopt;
}

// The point of the rail under a position nearest it along the rail, a
// sixteenth above the rail's cell (raised along a slope).
std::optional<Vec3> on_track(RuleContext& ctx, Vec3 p) {
    const auto pos = rail_under(ctx, p);
    if (!pos) return std::nullopt;
    const auto [a, b] = exits(static_cast<RailShape>(ctx.block(*pos).level()));
    const double x0 = pos->x + 0.5 + a[0] * 0.5, y0 = pos->y + 0.0625 + a[1] * 0.5, z0 = pos->z + 0.5 + a[2] * 0.5;
    const double x1 = pos->x + 0.5 + b[0] * 0.5, y1 = pos->y + 0.0625 + b[1] * 0.5, z1 = pos->z + 0.5 + b[2] * 0.5;
    const double dx = x1 - x0, dy = (y1 - y0) * 2.0, dz = z1 - z0;
    double t;
    if (dx == 0.0) t = p.z - pos->z;
    else if (dz == 0.0) t = p.x - pos->x;
    else t = ((p.x - x0) * dx + (p.z - z0) * dz) * 2.0;
    Vec3 out{x0 + dx * t, y0 + dy * t, z0 + dz * t};
    if (dy < 0.0) out.y += 1.0;
    else if (dy > 0.0) out.y += 0.5;
    return out;
}

double cart_limit(const Entity& e, bool wet) {
    if (e.minecart().load.type() == CartType::furnace) return wet ? .15 : .2;
    return wet ? .2 : .4;
}

// The clipped step and the velocity are separate. Even after moving
// just .2 blocks, the next push is applied to the full rail velocity.
void power_cart(contracts::FurnaceCart& drive, Vec3& v, bool wet) {
    const auto push = drive.push_x * drive.push_x + drive.push_y * drive.push_y + drive.push_z * drive.push_z;
    if (push > 1.e-7) {
        const auto speed = v.x * v.x + v.z * v.z;
        if (speed > .001) {
            // Project the push onto the moving cart. Gravity contributes
            // to this direction even on a horizontal rail.
            const double dot = drive.push_x * v.x + drive.push_y * v.y + drive.push_z * v.z;
            // Summed and multiplied in this order (carts_at_work, cart_trains).
            const double scale = 1. / (v.x * v.x + v.y * v.y + v.z * v.z);
            Vec3 projected{v.x * dot * scale, v.y * dot * scale, v.z * dot * scale};
            const auto length = std::sqrt(projected.x * projected.x + projected.y * projected.y +
                                          projected.z * projected.z);
            const auto magnitude = std::sqrt(push);
            drive.push_x = length < .0001 ? 0. : projected.x / length * magnitude;
            drive.push_y = length < .0001 ? 0. : projected.y / length * magnitude;
            drive.push_z = length < .0001 ? 0. : projected.z / length * magnitude;
        }
        v = {.8 * v.x + drive.push_x, 0., .8 * v.z + drive.push_z};
        if (wet) v = {v.x * .1, 0., v.z * .1};
    } else v = {.98 * v.x, 0., .98 * v.z};
    v = {v.x * .96, 0., v.z * .96};
    if (wet) v = {v.x * .95f, 0., v.z * .95f};
}

// One tick along a rail at `pos`: the minecart follows the rail's line,
// gains speed down a slope, brakes on an unpowered powered rail and is
// pushed along by a powered one.
void along_rail(RuleContext& ctx, Entity& e, Vec3& v, Vec3& p, BlockPos pos, BlockState rail, bool in_water,
                contracts::FurnaceCart* drive, bool& collided) {
    const auto start = on_track(ctx, p);
    const auto shape = static_cast<RailShape>(rail.level());
    const bool powered_kind = rail.variant() == static_cast<std::uint8_t>(blocks::RailKind::powered);
    const bool boost = powered_kind && rail.flag(), brake = powered_kind && !rail.flag();
    double y = pos.y;
    const double slope = in_water ? 0.0078125 * 0.2 : 0.0078125;
    switch (shape) {
    case RailShape::ascending_east: v.x -= slope; y += 1.0; break;
    case RailShape::ascending_west: v.x += slope; y += 1.0; break;
    case RailShape::ascending_north: v.z += slope; y += 1.0; break;
    case RailShape::ascending_south: v.z -= slope; y += 1.0; break;
    default: break;
    }
    const auto [a, b] = exits(shape);
    double ex = b[0] - a[0], ez = b[2] - a[2];
    const double length = std::sqrt(ex * ex + ez * ez);
    if (v.x * ex + v.z * ez < 0.0) ex = -ex, ez = -ez;
    const double speed = std::min(2.0, horizontal(v));
    v = {speed * ex / length, v.y, speed * ez / length};
    const bool pushed = cart::rider_input(ctx, e, v);
    if (brake && !pushed) {
        if (horizontal(v) < 0.03) v = {};
        else v = {v.x * 0.5, v.y * 0.0, v.z * 0.5};
    }
    const double x0 = pos.x + 0.5 + a[0] * 0.5, z0 = pos.z + 0.5 + a[2] * 0.5;
    const double x1 = pos.x + 0.5 + b[0] * 0.5, z1 = pos.z + 0.5 + b[2] * 0.5;
    const double dx = x1 - x0, dz = z1 - z0;
    double t;
    if (dx == 0.0) t = p.z - pos.z;
    else if (dz == 0.0) t = p.x - pos.x;
    else t = ((p.x - x0) * dx + (p.z - z0) * dz) * 2.0;
    p = {x0 + dx * t, y, z0 + dz * t};
    const double limit = cart_limit(e, in_water);
    const bool occupied = e.minecart().ride.read().seats[0].occupied();
    const double amount = occupied ? .75 : 1.;
    Vec3 step{std::clamp(v.x * amount, -limit, limit), 0.0, std::clamp(v.z * amount, -limit, limit)};
    Vec3 moved{};
    e.on_ground = move_entity(ctx, p, v, step, static_cast<double>(0.98f), static_cast<double>(0.7f), &e, &moved);
    collided = std::abs(moved.x - step.x) > 1.e-5 || std::abs(moved.z - step.z) > 1.e-5;
    entity_fell(ctx, e, p, moved, e.on_ground);
    // Reaching a raised end's cell, it climbs to it.
    const auto at_end = [&](const std::array<int, 3>& end) {
        return end[1] != 0 && static_cast<std::int32_t>(cell(p.x)) - pos.x == end[0] && static_cast<std::int32_t>(cell(p.z)) - pos.z == end[2];
    };
    if (at_end(a)) p.y += a[1];
    else if (at_end(b)) p.y += b[1];
    // Slowdown, then the speed a change of height gives or takes.
    if (drive) power_cart(*drive, v, in_water);
    else if (cart::inventory(e)) {
        // The two container variants use a float multiplier based on
        // the same 0..15 fullness signal used by a detector rail.
        // Rolling over a rail is not an inventory read. A sealed cart
        // gets no empty-slot bonus until an actual inventory access.
        const auto& load = *e.minecart().load;
        float drag = .98f;
        if (!load.loot) drag += (15 - cart::fullness(load)) * .001f;
        if (in_water) drag *= .95f;
        v = {v.x * drag, v.y * 0.0, v.z * drag};
    } else {
        const auto drag = occupied ? .997 : .96;
        v = {v.x * drag, v.y * 0.0, v.z * drag};
        // In single precision (cart_courses).
        const double wet = ctx.bundle().rules->id == contracts::portal_rules ? static_cast<double>(.95f) : .95;
        if (in_water) v = {v.x * wet, v.y * wet, v.z * wet};
    }
    if (const auto end = on_track(ctx, p); end && start) {
        const double gain = (start->y - end->y) * 0.05;
        const double h = horizontal(v);
        if (h > 0.0) v = {v.x * ((h + gain) / h), v.y, v.z * ((h + gain) / h)};
        p.y = end->y;
    }
    // Into another cell, the speed turns toward it.
    const auto cx = static_cast<std::int32_t>(cell(p.x)), cz = static_cast<std::int32_t>(cell(p.z));
    if (cx != pos.x || cz != pos.z) {
        const double h = horizontal(v);
        v = {h * (cx - pos.x), v.y, h * (cz - pos.z)};
    }
    if (!boost) return;
    const double h = horizontal(v);
    if (h > 0.01) {
        v = {v.x + v.x / h * 0.06, v.y, v.z + v.z / h * 0.06};
        return;
    }
    // From rest a powered rail pushes away from a solid block at one end.
    if (shape == RailShape::east_west) {
        if (is_conductor(ctx.block(pos.relative(Direction::west)))) v.x = 0.02;
        else if (is_conductor(ctx.block(pos.relative(Direction::east)))) v.x = -0.02;
    } else if (shape == RailShape::north_south) {
        if (is_conductor(ctx.block(pos.relative(Direction::north)))) v.z = 0.02;
        else if (is_conductor(ctx.block(pos.relative(Direction::south)))) v.z = -0.02;
    }
}
} // namespace

namespace {
// Java's float remainder keeps the dividend's sign, as std::fmod does.
float wrap_degrees(float f) {
    float r = std::fmod(f, 360.0f);
    if (r >= 180.0f) r -= 360.0f;
    if (r < -180.0f) r += 360.0f;
    return r;
}

Vec3 normalized(double x, double z) {
    const double d = std::sqrt(x * x + z * z);
    return d < 1.0e-5 ? Vec3{} : Vec3{x / d, 0.0, z / d};
}

// Minecart `pushed` (b) meets minecart `pusher` (a), which is at `at` with the
// velocity `va`: when the direction to the pusher lies within about 37 degrees
// of the pushed one's yaw, both keep a fifth of their velocity and take the
// average of the two, pushed apart by 0.05 along the line between them (less
// beyond a block apart).
struct Meeting { Vec3 pusher, pushed; };

std::optional<Meeting> meeting(const Entity& a, Vec3 at, Vec3 va, const Entity& b) {
    double dx = at.x - b.position.x, dz = at.z - b.position.z;
    double d = dx * dx + dz * dz;
    if (d < static_cast<double>(1.0e-4f)) return {};
    d = std::sqrt(d);
    dx /= d;
    dz /= d;
    const double scale = std::min(1.0 / d, 1.0);
    dx = dx * scale * static_cast<double>(0.1f) * 0.5;
    dz = dz * scale * static_cast<double>(0.1f) * 0.5;
    const auto toward = normalized(at.x - b.position.x, at.z - b.position.z);
    const float radians = b.minecart().yaw * static_cast<float>(std::numbers::pi / 180.0);
    const auto facing = normalized(static_cast<double>(table_cos(radians)), static_cast<double>(table_sin(radians)));
    if (std::abs(toward.x * facing.x + toward.z * facing.z) < static_cast<double>(0.8f)) return {};
    const auto vb = b.velocity;
    const bool engine_a = a.minecart().load.type() == CartType::furnace;
    const bool engine_b = b.minecart().load.type() == CartType::furnace;
    if (engine_a != engine_b) {
        // The heavier car retains its momentum even when out of fuel.
        const auto engine = engine_a ? va : vb;
        const auto trailer = engine_a ? vb : va;
        const auto sign = engine_a ? -1. : 1.;
        const Vec3 pulled{trailer.x * .2 + (engine.x + sign * dx), trailer.y, trailer.z * .2 + (engine.z + sign * dz)};
        const Vec3 slowed{engine.x * .95, engine.y, engine.z * .95};
        return engine_a ? Meeting{slowed, pulled} : Meeting{pulled, slowed};
    }
    const double ax = (va.x + vb.x) / 2.0, az = (va.z + vb.z) / 2.0;
    return Meeting{{va.x * 0.2 + (ax + dx), va.y, va.z * 0.2 + (az + dz)}, {vb.x * 0.2 + (ax - dx), vb.y, vb.z * 0.2 + (az - dz)}};
}

void push_minecart(RuleContext& ctx, EntityId pushed, EntityId pusher) {
    const auto* b = ctx.peek_entity(pushed);
    const auto* a = ctx.peek_entity(pusher);
    if (!a || !b) return;
    if (const auto after = meeting(*a, a->position, a->velocity, *b)) {
        set_speed(ctx, *ctx.entity(pushed), after->pushed);
        set_speed(ctx, *ctx.entity(pusher), after->pusher);
    }
}

// After its move a minecart turns its yaw toward where it came from (half a
// turn more when flipped) and flips when the yaw would swing by 170 degrees
// or more. Then it pushes the minecarts its box, 0.2 wider sideways, meets;
// moving faster than 0.1 it picks up a creature or a boat there
// (boats::rail_seat).
bool after_move(RuleContext& ctx, EntityId id, Vec3 start, float yaw_before) {
    auto* e = ctx.entity(id);
    if (!cart::improved(ctx)) {
        const double dx = start.x - e->position.x, dz = start.z - e->position.z;
        if (dx * dx + dz * dz > 0.001) {
            e->minecart().yaw = static_cast<float>(std::atan2(dz, dx) * 180.0 / std::numbers::pi);
            if (e->minecart().flipped) e->minecart().yaw += 180.0f;
        }
        const double swing = wrap_degrees(e->minecart().yaw - yaw_before);
        if (swing < -170.0 || swing >= 170.0) {
            e->minecart().yaw += 180.0f;
            e->minecart().flipped = !e->minecart().flipped;
        }
        e->minecart().yaw = std::fmod(e->minecart().yaw, 360.0f);
        // A pitch that a command gave lasts until this move (vehicles/told).
        if (ctx.bundle().rules->id == contracts::portal_rules) e->minecart().pitch = 0.f;
    }
    // The single precision number: two carts 1.18 apart still meet (chains).
    // Older rule sets keep the distance of their release.
    const double wide = ctx.bundle().rules->id == contracts::portal_rules ? 0.2f : 0.2;
    const auto reach = entity_box(*e).inflate(wide, 0.0, wide);
    const bool open = ctx.bundle().rules->id == contracts::portal_rules && e->minecart().load.type() == CartType::passenger &&
                      e->velocity.x * e->velocity.x + e->velocity.z * e->velocity.z > 0.01;
    bool taken = open && (e->minecart().ride.read().seats[0].occupied() || !e->aboard.read().seats.empty());
    for (const auto other : all_in_section_order(ctx, entities_intersecting(ctx, reach))) {
        if (other == id) continue;
        const auto* o = ctx.peek_entity(other);
        if (!o) continue;
        if (o->kind == EntityKind::minecart) {
            if (!cart::improved(ctx)) push_minecart(ctx, other, id);
        }
        // An open one faster than 0.1 also pushes the creatures it does not
        // take along (cart_passengers, full_carts_meet).
        else if (open && (boats::pushable(*o) || o->kind == EntityKind::boat) && !ctx.vehicle_of(other).value && !stacks::beneath(ctx, other, id)) {
            if (taken || !boats::rides_rails(*o)) push_other(ctx, id, other);
            else taken = true;
        }
    }
    return open;
}
} // namespace

contracts::Vec3 cart::touch(RuleContext& ctx, const Entity& e, Vec3 at, Vec3 v) {
    const auto box = physics::box_at(at, static_cast<double>(0.98f), static_cast<double>(0.7f)).inflate(1.0e-7, 1.0e-7, 1.0e-7);
    const auto id = e.id;
    for (const auto other : all_in_section_order(ctx, entities_intersecting(ctx, box))) {
        const auto* o = other == id ? nullptr : ctx.peek_entity(other);
        if (!o || o->kind != EntityKind::minecart) continue;
        if (const auto after = meeting(*ctx.peek_entity(id), at, v, *o)) {
            set_speed(ctx, *ctx.entity(other), after->pushed);
            if (valid_velocity(after->pusher)) v = after->pusher;
        }
    }
    return v;
}

static void decay_damage(CartRecord& load) {
    if (load && (load->hurt || load->damage > 0.f)) {
        auto state = *load;
        if (state.hurt) --state.hurt;
        state.damage = std::max(0.f, state.damage - 1.f);
        if (state.type == CartType::passenger && !state.reversed && !state.hurt &&
            !state.damage && state.name.empty()) load = {};
        else load = CartRecord(std::move(state));
    }
}

// The stand takes a quarter of the push it gives; one farther than the root of
// 0.2 from it does not feel it (carts_and_stands, cart_passengers).
void boats::stand_among_carts(RuleContext& ctx, EntityId stand) {
    const auto* self = ctx.peek_entity(stand);
    if (!self || ctx.vehicle_of(stand).value) return;
    for (const auto id : all_in_section_order(ctx, entities_intersecting(ctx, entity_box(*self)))) {
        const auto* cart = ctx.peek_entity(id);
        if (!cart || cart->kind != EntityKind::minecart || cart->minecart().load.type() != CartType::passenger) continue;
        self = ctx.peek_entity(stand);
        double dx = self->position.x - cart->position.x, dz = self->position.z - cart->position.z;
        double d = dx * dx + dz * dz;
        if (d > 0.2 || d < static_cast<double>(1.0e-4f)) continue;
        d = std::sqrt(d);
        dx /= d;
        dz /= d;
        const double scale = std::min(1.0 / d, 1.0);
        dx = dx * scale * static_cast<double>(0.1f) * 0.5;
        dz = dz * scale * static_cast<double>(0.1f) * 0.5;
        auto& pushed = *ctx.entity(id);
        set_speed(ctx, pushed, {pushed.velocity.x - dx, pushed.velocity.y, pushed.velocity.z - dz});
        auto& back = *ctx.entity(stand);
        set_speed(ctx, back, {back.velocity.x + dx / 4.0, back.velocity.y, back.velocity.z + dz / 4.0});
    }
}

void run_minecart(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    decay_damage(e.minecart().load);
    // What water held it at the end of its last tick.
    std::optional<contracts::FurnaceCart> drive;
    if (e.minecart().load.type() == CartType::furnace)
        drive = std::get<contracts::FurnaceCart>(e.minecart().load->device);
    const bool in_water = e.minecart().in_water;
    auto v = e.velocity;
    if (!e.extra(EntityExtras::weightless)) v.y -= in_water ? 0.005 : 0.04;
    const auto start = e.position;
    auto p = start;
    bool activated = false, collided = false;
    const auto fall = e.fall_distance;
    if (cart::improved(ctx)) {
        cart::roll(ctx, e, p, v, drive ? &*drive : nullptr, activated, collided);
    } else if (const auto pos = rail_under(ctx, p)) {
        const auto rail = ctx.block(*pos);
        along_rail(ctx, e, v, p, *pos, rail, in_water, drive ? &*drive : nullptr, collided);
        activated = rail.variant() == std::to_underlying(blocks::RailKind::activator) && rail.flag();
        if (rail.variant() == std::to_underlying(blocks::RailKind::activator) &&
            e.minecart().load.type() == CartType::hopper && rail.flag() != e.minecart().load->disabled) {
            auto state = *e.minecart().load;
            state.disabled = rail.flag();
            e.minecart().load = CartRecord(std::move(state));
        }
    } else {
        const double limit = cart_limit(e, in_water);
        v.x = std::clamp(v.x, -limit, limit);
        v.z = std::clamp(v.z, -limit, limit);
        if (e.on_ground) v = {v.x * 0.5, v.y * 0.5, v.z * 0.5};
        Vec3 moved{};
        const auto step = v;
        e.on_ground = move_entity(ctx, p, v, static_cast<double>(0.98f), static_cast<double>(0.7f), &e, &moved);
        collided = std::abs(moved.x - step.x) > 1.e-5 || std::abs(moved.z - step.z) > 1.e-5;
        entity_fell(ctx, e, p, moved, e.on_ground);
        // A cart meets only the cells it ends in, however far it went (bubble_columns, honey_slides).
        (void)slide_on_honey(ctx, e, p, p, v, static_cast<double>(0.98f), static_cast<double>(0.7f), false);
        if (!e.on_ground) v = {v.x * 0.95, v.y * 0.95, v.z * 0.95};
        // A minecart that landed on a slime block loses horizontal speed
        // there once more than other entities do (both official servers;
        // slime_landing).
        const auto under = ground_cell(ctx, physics::box_at(p, static_cast<double>(0.98f), static_cast<double>(0.7f)), p, moved, e.on_ground, 0.2);
        if (e.on_ground && std::abs(v.y) < 0.1 && ctx.world().contains_y(under.y) && ctx.block(under).is(BlockType::slime_block)) {
            const double keep = 0.4 + std::abs(v.y) * 0.2;
            v = {v.x * keep, v.y, v.z * keep};
        }
    }
    // Columns push it again at the end of its tick.
    if (ctx.bundle().rules->id == contracts::portal_rules)
        lift_in_columns(ctx, p, p, v, static_cast<double>(0.98f), static_cast<double>(0.7f), false);
    e.velocity = v;
    if (drive) {
        if (drive->fuel > 0) --drive->fuel;
        if (drive->fuel <= 0) drive->push_x = drive->push_y = drive->push_z = 0.;
        drive->burning = drive->fuel > 0;
        if (*drive != std::get<contracts::FurnaceCart>(e.minecart().load->device)) {
            auto data = *e.minecart().load;
            data.device = *drive;
            e.minecart().load = CartRecord(std::move(data));
        }
    }
    const auto water = water_at(ctx, physics::box_at(p, static_cast<double>(0.98f), static_cast<double>(0.7f)));
    e.minecart().in_water = water.inside;
    // The current pushes it at the end of its tick (duper_variants).
    if (ctx.bundle().rules->id == contracts::portal_rules && water.inside)
        e.velocity = {e.velocity.x + water.push.x, e.velocity.y + water.push.y, e.velocity.z + water.push.z};
    const float yaw_before = e.minecart().yaw;
    const auto rider = e.vehicle_ride().read().seats[0].player;
    relocate(ctx, id, start, p);
    // The cart rolls on the server; only its own movement counts.
    const auto length = std::lround(100. * std::hypot(p.x - start.x, p.y - start.y, p.z - start.z));
    if (length > 0 && rider != contracts::PlayerKey{} && ctx.presence_of(rider))
        statistics::award(ctx, ctx.player(rider), "minecraft:minecart_one_cm", static_cast<std::int32_t>(length));
    // Lava breaks it in the tick it reaches it (vehicles_in_fire); one with
    // TNT is lit instead. Fire does so over three ticks, which waits for a
    // record of a burning cart.
    // The older release looks at the lava it stood in as the tick began
    // (inside_blocks_a).
    const auto stood = ctx.bundle().rules->lava == contracts::LavaContact::after_move ? p : start;
    if (ctx.bundle().rules->id == contracts::portal_rules &&
        in_lava(ctx, physics::box_at(stood, static_cast<double>(0.98f), static_cast<double>(0.7f))) &&
        cart::damage(ctx, id, 8.f, cart::Impact::fire) && !ctx.peek_entity(id)) return;
    const bool fast = after_move(ctx, id, start, yaw_before);
    if (ctx.bundle().rules->id == contracts::portal_rules) boats::rail_seat(ctx, id, activated, fast);
    if (const auto* now = ctx.peek_entity(id); now && now->kind == EntityKind::minecart) {
        if (now->minecart().load.type() == CartType::tnt)
            cart::turn_explosive(ctx, id, activated, collided, now->on_ground ? fall : 0.);
        else if (now->minecart().load.type() == CartType::hopper) cart::collect(ctx, *now);
        else if (now->minecart().load.type() == CartType::spawner) animal::tick_cart_spawner(ctx, id);
        else if (now->minecart().load.type() == CartType::command) command_cell::vehicle(ctx, id, activated);
    }
}

void run_boat(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    auto& hull = e.boat();
    const bool live = ctx.bundle().rules->id == contracts::portal_rules;
    hull.fittings.fresh_fire = false;
    decay_damage(hull.load);
    const auto box = entity_box(e);
    auto v = e.velocity;
    const auto water = water_at(ctx, box);
    const bool wet = water.inside;
    if (wet) v = {v.x + water.push.x, v.y + water.push.y, v.z + water.push.z};
    BoatStatus status = BoatStatus::in_air;
    std::optional<float> level;
    float land = 0.0f;
    if (const auto under = submerged(ctx, box)) {
        status = *under;
    } else if ((level = water_level(ctx, box))) {
        status = BoatStatus::in_water;
    } else if ((land = ground_friction(ctx, box)) > 0.0f) {
        status = BoatStatus::on_land;
    }
    const auto start = e.position;
    auto p = start;
    const bool underwater = status == BoatStatus::under_water || status == BoatStatus::under_flowing_water;
    if (live && hull.ride.read().seats[0].player != contracts::PlayerKey{}) {
        // The controlling player supplies the hull transform.
        hull.status = std::to_underlying(status);
        hull.last_dy = 0;
        e.velocity = {};
        boats::passengers(ctx, id, underwater, status == BoatStatus::on_land);
        return;
    }
    // A boat just summoned or loaded has no state before (0).
    if (e.boat().status == static_cast<std::uint8_t>(BoatStatus::in_air) && status != BoatStatus::in_air && status != BoatStatus::on_land) {
        // Out of the air into water: it stands on the surface.
        p.y = surface_above(ctx, box, e.boat().last_dy) - boat_height + 0.101;
        v.y = 0.0;
        e.boat().last_dy = 0.0;
        status = BoatStatus::in_water;
    } else {
        double gravity = -boat_gravity, buoyancy = 0.0, friction = static_cast<double>(0.9f);
        switch (status) {
        case BoatStatus::in_water:
            buoyancy = (static_cast<double>(*level) - p.y) / boat_height;
            break;
        case BoatStatus::under_flowing_water: gravity = -7.0e-4; break;
        case BoatStatus::under_water: buoyancy = static_cast<double>(0.01f); friction = static_cast<double>(0.45f); break;
        case BoatStatus::in_air: break;
        case BoatStatus::on_land: friction = static_cast<double>(land); break;
        }
        if (hull.fittings.no_gravity) gravity = 0.;
        v = {v.x * friction, v.y + gravity, v.z * friction};
        if (buoyancy > 0.0) v.y = (v.y + buoyancy * boat_lift) * 0.75;
    }
    const auto before = p;
    Vec3 moved{};
    e.on_ground = move_entity(ctx, p, v, boat_width, boat_height, &e, &moved);
    if (live) {
        // Its fall counts for the powder snow it lands on (snow_catches).
        if (wet) e.fall_distance = 0.;
        else entity_fell(ctx, e, p, moved, e.on_ground);
    }
    submerged_columns(ctx, before, p, v.y);
    if (live) (void)slide_on_honey(ctx, e, start, p, v, boat_width, boat_height, false);
    e.boat().last_dy = p.y - before.y;
    e.velocity = v;
    e.boat().status = static_cast<std::uint8_t>(status);
    relocate(ctx, id, start, p);
    if (live) boats::passengers(ctx, id, underwater, status == BoatStatus::on_land);
    push_apart(ctx, id, underwater);
}

} // namespace circuit::gameplay::detail
