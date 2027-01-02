// SPDX-License-Identifier: AGPL-3.0-only
#include "piston_motion.hpp"
#include "collision_cells.hpp"
#include "ender_eye.hpp"
#include "shell.hpp"
#include "boat.hpp"
#include "body_candidates.hpp"
#include "ground_walk.hpp"
#include "growth.hpp"
#include "internal.hpp"
#include "block_path.hpp"
#include "creature_drag.hpp"
#include "scaffolding.hpp"
#include "sensor.hpp"
#include "gateway.hpp"
#include "fishing.hpp"
#include "ominous_item.hpp"
#include "fangs.hpp"
#include "wall_mount.hpp"
#include "precipitation.hpp"
#include "zombie.hpp"
#include "cauldron_contact.hpp"
#include <circuit/gameplay/shifted_shapes.hpp>
#include <circuit/contracts/cauldron_contact.hpp>
#include "animal_internal.hpp"
#include "mob_reward.hpp"
#include "endermite.hpp"
#include "area_cloud.hpp"
#include "fireball.hpp"
#include "creeper.hpp"
#include <circuit/gameplay/animal_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include "fish_turn.hpp"
#include "item_travel.hpp"
#include <limits>
#include <stdexcept>
#include <tuple>
#include <circuit/gameplay/fish.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <cmath>
#include <memory>
#include <tuple>

// Item entities, as both official servers run them (checked against their
// traces of falling, sliding, resting and merging items; minecraft.wiki
// "Item (entity)" and "Entity"). Each tick:
// - the tick count goes up, and the pickup delay down;
// - currents push it (also after the move), and in water it floats up
//   instead of falling; otherwise gravity takes 0.04 from the vertical
//   velocity;
// - inside a block it moves out of it (see "inside blocks"): it moves
//   through blocks then, keeping whether it was on the ground, without
//   being slowed by the block it is in;
// - the item moves, unless it rests on the ground with a horizontal velocity
//   whose square is at most 1e-5, in which case it moves only when its tick
//   count plus its id is a multiple of 4; an item that moves inside a hopper
//   may be taken by it;
// - after a move the velocity is damped: horizontally by 0.98 (the block's
//   slipperiness times 0.98 on the ground), both in single precision, and
//   vertically by 0.98; an item on the ground bounces back up at half its
//   downward speed;
// - every 40 ticks, and every 2 ticks when the move took it into another
//   block, it merges with items next to it;
// - its age goes up; at 6000 the item despawns.
namespace circuit::gameplay {
namespace {
using contracts::Vec3;
constexpr double gravity = 0.04;
constexpr double item_size = 0.25;

// A full cube: what entities collide with in unloaded chunks at any height
// (they do not enter them). Above and below the others there is nothing.
constexpr registry::Box full_cube{0.0, 0.0, 0.0, 1.0, 1.0, 1.0};

bool live(const RuleContext& ctx) { return ctx.bundle().rules->id == contracts::portal_rules; }

bool is_powder_snow(BlockState s) {
    static const auto snow = registry::block(registry::find_block(registry::releases().front(), "powder_snow").value()).first_state;
    return s.is(BlockType::other) && s.registry_state() == snow;
}

// The top of powder snow for a body: what has fallen more than 2.5 blocks stops
// just below its top, and falling blocks land on it as on a whole block
// otherwise. The others sink into it (snow_catches, falling_into_blocks).
const registry::Box* snow_floor(const RuleContext& ctx, const Entity* self) {
    static constexpr registry::Box crust{0., 0., 0., 1., static_cast<double>(.9f), 1.};
    if (!self || !live(ctx)) return nullptr;
    if (self->fall_distance > 2.5) return &crust;
    return self->kind == EntityKind::falling_block ? &full_cube : nullptr;
}

// A moving block collides where it stands in its move.
// What moves with the block or arm at `mover` is left out.
auto shapes(RuleContext& ctx, std::optional<double> strider_feet = {}, const registry::Box* snow = nullptr,
            std::optional<BlockPos> mover = {}, std::optional<double> walker_feet = {}) {
    // All callers consume the span before asking for the next cell.
    return [&ctx, strider_feet, snow, mover, walker_feet, moving = std::vector<registry::Box>{}]
           (contracts::BlockPos p) mutable -> std::span<const registry::Box> {
        if (!ctx.world().contains_y(p.y))
            return ctx.chunk_generation(contracts::chunk_of(p)) ? std::span<const registry::Box>{} : std::span{&full_cube, 1};
        const auto s = ctx.block(p);
        if (s.is_air()) return {};
        if (s.is_unloaded() || s == blocks::stone()) return {&full_cube, 1};
        // Only an exposed lava source can catch a strider descending
        // from above. Bodies submerged below the lip rise through it.
        if (strider_feet && *strider_feet >= p.y + .5 - 1.e-7 && is_lava_source(s) &&
            !is_lava(ctx.block(p.relative(Direction::up)))) {
            static constexpr registry::Box surface{0., 0., 0., 1., .5, 1.};
            return {&surface, 1};
        }
        if (s.is(BlockType::moving_piston)) {
            moving = detail::moving_block_boxes(ctx, p, !mover || !detail::moves_along(ctx, *mover, p));
            return moving;
        }
        if (snow && is_powder_snow(s)) return {snow, 1};
        // A creature walks through scaffolding unless it stands on top (nav_cost).
        if (walker_feet && *walker_feet < p.y + 1. - 1.e-5 && scaffold::present(s)) return {};
        return physics::collision_boxes(s, p, ctx.bundle());
    };
}

// The water a cell holds: a waterlogged block, a sea plant and a bubble column
// hold a source. Rules before the live ones only know water blocks.
BlockState water_in(const RuleContext& ctx, BlockState s) {
    if (!s.is(BlockType::water) && !s.is_unloaded() && live(ctx) && detail::holds_water_fluid(s)) return blocks::water_source();
    return s;
}

// The boats that meet an area, in the order of their ids.
std::vector<EntityId> boats_meeting(RuleContext& ctx, const physics::Aabb& area) {
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    auto ids = ctx.boats_in_cells({cell(area.min_x) - 1, cell(area.min_y) - 1, cell(area.min_z) - 1},
                                  {cell(area.max_x) + 1, cell(area.max_y), cell(area.max_z) + 1});
    std::erase_if(ids, [&](EntityId id) { return !detail::entity_box(*ctx.peek_entity(id)).intersects(area); });
    return ids;
}

// A boat holds items and orbs inside it as a block does (boats_over_items,
// boats_meet).
bool inside_boat(RuleContext& ctx, const physics::Aabb& box) {
    return live(ctx) && !boats_meeting(ctx, box.deflate(1.0e-7)).empty();
}

// ---- inside blocks ---------------------------------------------------------
//
// Items and experience orbs inside a block move out of it (minecraft.wiki
// "Item (entity)" and "Entity"; fitted to both official servers' traces of
// items and orbs in stone, glass, slabs, chests, fences and soul sand, under
// a block set on them and under landed sand, every value exact):
// - one is inside when its box, less 1e-7 on each side, overlaps a collision
//   box;
// - moving out, its velocity is scaled by 0.75 and then set, along the way
//   out, to 0.1 plus 0.2 times a float of its own random, in single
//   precision;
// - the way out leaves the cell holding the middle of its box through the
//   nearest of the cell's north, south, west, east and top faces (ties in
//   that order) whose neighbor is not a full cube, or through the top when
//   none is; never down.
bool inside_shapes(RuleContext& ctx, const physics::Aabb& box) {
    const auto area = box.deflate(1.0e-7);
    auto at = shapes(ctx);
    bool hit = false;
    physics::for_each_cell(area, [&](BlockPos p) {
        for (const auto& b : at(p)) hit |= physics::world_box(p, b).intersects(area);
    });
    return hit;
}
bool inside_blocks(RuleContext& ctx, const physics::Aabb& box) {
    return inside_shapes(ctx, box) || inside_boat(ctx, box);
}

// A moving block counts by all its parts: a retracting piston at the end of
// its move fills its cell, half way it does not (arms_draw_back, hanging_moves).
bool full_cube_at(RuleContext& ctx, BlockPos p) {
    auto at = shapes(ctx);
    const auto boxes = at(p);
    if (boxes.size() == 1 || !live(ctx)) {
        if (boxes.size() != 1) return false;
        const auto& b = boxes.front();
        return b.min_x == 0.0 && b.min_y == 0.0 && b.min_z == 0.0 && b.max_x == 1.0 && b.max_y == 1.0 && b.max_z == 1.0;
    }
    if (!ctx.world().contains_y(p.y) || !ctx.block(p).is(BlockType::moving_piston)) return false;
    std::vector<double> xs{0., 1.}, ys{0., 1.}, zs{0., 1.};
    const auto edge = [](std::vector<double>& to, double v) { if (v > 0. && v < 1.) to.push_back(v); };
    for (const auto& b : boxes) {
        edge(xs, b.min_x), edge(xs, b.max_x);
        edge(ys, b.min_y), edge(ys, b.max_y);
        edge(zs, b.min_z), edge(zs, b.max_z);
    }
    for (auto* cuts : {&xs, &ys, &zs}) std::ranges::sort(*cuts);
    for (std::size_t x = 1; x < xs.size(); ++x)
        for (std::size_t y = 1; y < ys.size(); ++y)
            for (std::size_t z = 1; z < zs.size(); ++z)
                if (std::ranges::none_of(boxes, [&](const registry::Box& b) {
                        return b.min_x <= xs[x - 1] && b.max_x >= xs[x] && b.min_y <= ys[y - 1] && b.max_y >= ys[y] &&
                               b.min_z <= zs[z - 1] && b.max_z >= zs[z];
                    })) return false;
    return true;
}

void move_out(RuleContext& ctx, Entity& e, const physics::Aabb& box, Vec3& v) {
    const Vec3 middle{e.position.x, (box.min_y + box.max_y) / 2.0, e.position.z};
    const auto cell = contracts::block_of(middle);
    const double fx = middle.x - cell.x, fy = middle.y - cell.y, fz = middle.z - cell.z;
    const std::array<std::pair<Direction, double>, 5> ways{
        {{Direction::north, fz}, {Direction::south, 1.0 - fz}, {Direction::west, fx}, {Direction::east, 1.0 - fx}, {Direction::up, 1.0 - fy}}};
    auto way = Direction::up;
    double nearest = std::numeric_limits<double>::max();
    for (const auto& [d, distance] : ways)
        if (distance < nearest && !full_cube_at(ctx, cell.relative(d))) {
            way = d;
            nearest = distance;
        }
    auto r = detail::own_random(e);
    const auto speed = static_cast<double>(r.next_float() * 0.2f + 0.1f);
    detail::keep_random(e, r);
    v = {v.x * 0.75, v.y * 0.75, v.z * 0.75};
    switch (way) {
    case Direction::north: v.z = -speed; break;
    case Direction::south: v.z = speed; break;
    case Direction::west: v.x = -speed; break;
    case Direction::east: v.x = speed; break;
    default: v.y = speed; break;
    }
}

} // namespace

// minecraft.wiki "Slipperiness": 0.6 but for ice (0.98), blue ice (0.989)
// and slime blocks (0.8).
float detail::slipperiness(BlockState s) {
    if (s.is(BlockType::slime_block)) return 0.8f;
    if (!s.is(BlockType::other)) return 0.6f;
    const auto block = registry::block_of(s.registry_state());
    if (!block) return 0.6f;
    const auto name = registry::block(*block).name;
    if (name == "ice" || name == "packed_ice" || name == "frosted_ice") return 0.98f;
    if (name == "blue_ice") return 0.989f;
    return 0.6f;
}

namespace {
using detail::slipperiness;

// ---- water ---------------------------------------------------------------
//
// Fitted to both official servers' traces of items in still water, in
// channels of flowing water, on ice under flowing water, around a corner
// and in falling water, every value exact. minecraft.wiki "Water": a cell
// holds level/9 of water (a source or falling water 8/9, a full block under
// more water), and its current is the sum of the flows to and from its four
// neighbors; falling water flows down.

// The water a cell holds, in ninths of a block, ignoring water above.
float own_height(BlockState s) {
    if (!s.is(BlockType::water)) return 0.0f;
    const int amount = s.flag() || s.level() == 0 ? 8 : 8 - s.level();
    return static_cast<float>(amount) / 9.0f;
}

Vec3 normalized(Vec3 v) {
    const double length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    return length < 1.0e-4 ? Vec3{} : Vec3{v.x / length, v.y / length, v.z / length};
}

// The direction of a water cell's current: toward neighbors with less water,
// and toward water below an open neighbor; falling water beside a whole face
// also flows down.
Vec3 current(RuleContext& ctx, BlockPos p, BlockState water) {
    const double own = own_height(water);
    double dx = 0.0, dz = 0.0;
    for (const auto dir : {Direction::north, Direction::south, Direction::west, Direction::east}) {
        const auto n = p.relative(dir);
        const auto there = water_in(ctx, ctx.block(n));
        if (there.is_unloaded() || !detail::holds_water(there)) continue;
        const double g = own_height(there);
        double h = 0.0;
        if (g == 0.0) {
            const auto below = water_in(ctx, ctx.block(n.relative(Direction::down)));
            if (!below.is_unloaded() && detail::holds_water(below)) {
                const double g2 = own_height(below);
                if (g2 > 0.0) h = own - (g2 - static_cast<double>(8.0f / 9.0f));
            }
        } else {
            h = own - g;
        }
        if (h != 0.0) {
            const auto o = contracts::offset(dir);
            dx += o.dx * h;
            dz += o.dz * h;
        }
    }
    Vec3 flow{dx, 0.0, dz};
    if (water.flag()) {
        for (const auto dir : {Direction::north, Direction::south, Direction::west, Direction::east}) {
            const auto n = p.relative(dir);
            const auto side = contracts::opposite(dir);
            if (detail::face_sturdy(ctx, ctx.block(n), side) || detail::face_sturdy(ctx, ctx.block(n.relative(Direction::up)), side)) {
                const auto across = normalized(flow);
                flow = {across.x, -6.0, across.z};
                break;
            }
        }
    }
    return normalized(flow);
}

} // namespace

namespace detail {
InWater water_at(RuleContext& ctx, const physics::Aabb& entity) {
    const auto box = entity.deflate(0.001);
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    InWater out;
    Vec3 sum{};
    int count = 0;
    for (auto x = cell(box.min_x); x <= cell(box.max_x); ++x)
        for (auto y = cell(box.min_y); y <= cell(box.max_y); ++y)
            for (auto z = cell(box.min_z); z <= cell(box.max_z); ++z) {
                const contracts::BlockPos p{x, y, z};
                if (!ctx.world().contains_y(p.y)) continue;
                const auto s = water_in(ctx, ctx.block(p));
                if (!s.is(BlockType::water)) continue;
                // The surface's height in single precision, as the target versions add it.
                const double top = static_cast<double>(static_cast<float>(y) + fluid_height(s, water_in(ctx, ctx.block(p.relative(Direction::up)))));
                if (top < box.min_y) continue;
                out.inside = true;
                out.depth = std::max(out.depth, top - box.min_y);
                auto flow = current(ctx, p, s);
                if (out.depth < 0.4) flow = {flow.x * out.depth, flow.y * out.depth, flow.z * out.depth};
                sum = {sum.x + flow.x, sum.y + flow.y, sum.z + flow.z};
                ++count;
            }
    if (std::sqrt(sum.x * sum.x + sum.y * sum.y + sum.z * sum.z) > 0.0) {
        // The mean is a product with 1 / count, which rounds its own way for three cells (random_cells_a).
        if (const double share = 1.0 / count; live(ctx)) sum = {sum.x * share, sum.y * share, sum.z * share};
        else sum = {sum.x / count, sum.y / count, sum.z / count};
        const double length = std::sqrt(sum.x * sum.x + sum.y * sum.y + sum.z * sum.z);
        out.push = {sum.x / length * 0.014, sum.y / length * 0.014, sum.z / length * 0.014};
    }
    return out;
}

namespace {
bool is_soul_sand(BlockState s) {
    if (!s.is(BlockType::other)) return false;
    const auto block = registry::block_of(s.registry_state());
    return block && registry::block(*block).name == "soul_sand";
}
float speed_factor(BlockState s) { return s.is(BlockType::honey_block) || is_soul_sand(s) ? 0.4f : 1.0f; }
} // namespace

bool move_entity(RuleContext& ctx, Vec3& position, Vec3& velocity, double width, double height, const Entity* self, Vec3* moved) {
    return move_entity(ctx, position, velocity, velocity, width, height, self, moved);
}

static bool move_body(RuleContext&, Vec3&, Vec3&, Vec3, double, double, const Entity*, Vec3*, float,
                      std::optional<BlockPos> support = {}, std::optional<BlockPos> mover = {});

void slope_step(RuleContext& ctx, const Entity& cart, BlockPos support, Vec3& p, Vec3 movement, Vec3& done) {
    Vec3 v = movement;
    move_body(ctx, p, v, movement, double(.98f), double(.7f), &cart, &done, 0.f, support);
}

// The kinds the target versions count as living.
static bool living(const Entity& e) noexcept {
    return animal_species(e.kind) || e.kind == EntityKind::endermite || e.undead_family() || e.fish_family() || e.has_ground_body();
}

static std::string_view block_name(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto block = registry::block_of(s.registry_state());
    return block ? registry::game_name(*block) : std::string_view{};
}

// What holds back a body that is not living: a cobweb its box reaches, or
// powder snow, where its last move ended (inside_blocks, items_on_shapes,
// items_against_shapes); the snow only below its crust after a fall that ends
// on that, and only on 1.21.8 (snow_catches). Berry bushes let it pass. Read from where it stands, as
// the entity has no record of its last contact: a block put there or taken
// away since then counts one move early.
static CreatureDrag held_back(RuleContext& ctx, const Entity& e, const physics::Aabb& box) {
    if (living(e) || e.tick_count <= 1) return CreatureDrag::none;
    auto found = CreatureDrag::none;
    const auto inner = box.deflate(1.0e-7);
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    for (auto x = cell(inner.min_x); x <= cell(inner.max_x); ++x)
        for (auto y = cell(inner.min_y); y <= cell(inner.max_y); ++y)
            for (auto z = cell(inner.min_z); z <= cell(inner.max_z); ++z) {
                if (!ctx.world().contains_y(y)) continue;
                const auto name = block_name(ctx.block({x, y, z}));
                if (name == "cobweb") found = CreatureDrag::cobweb;
                else if (name == "powder_snow" && (e.fall_distance <= 2.5 || ctx.bundle().protocol == 769 || inner.min_y < y + static_cast<double>(.9f))) found = CreatureDrag::powder_snow;
            }
    return found;
}

bool caught(RuleContext& ctx, const Entity& e, Vec3 position) {
    auto there = e;
    there.position = position;
    return live(ctx) && held_back(ctx, there, entity_box(there)) != CreatureDrag::none;
}

// How far below itself a body takes the floor that slows it: items and orbs
// just under a block, the others half a block (floor_reach).
static double floor_reach(RuleContext& ctx, const Entity* self) {
    const bool small = self && live(ctx) && (self->kind == EntityKind::item || self->kind == EntityKind::experience_orb);
    return small ? 0.999999 : 0.500001;
}

void lift_in_columns(RuleContext& ctx, Vec3 from, Vec3 to, Vec3& velocity, double width, double height, bool in_move) {
    const auto touch = [&](BlockPos p, BlockState s) {
        if (!is_bubble_column(s)) return;
        const bool down = bubble_drags(s);
        const auto over = p.relative(Direction::up);
        if (ctx.world().contains_y(over.y) && !ctx.block(over).is_air()) {
            velocity.y = down ? std::max(-0.3, velocity.y - 0.03) : std::min(0.7, velocity.y + 0.06);
            return;
        }
        velocity.y = down ? std::max(-0.9, velocity.y - 0.03) : std::min(1.8, velocity.y + 0.1);
        // Two drops and two bubbles, each at a place of its own.
        for (int i = 0; i < 8; ++i) (void)ctx.random_double();
    };
    if (in_move) cells_moved_through(ctx, from, to, width, height, touch);
    else cells_reached(ctx, from, to, width, height, touch);
}

bool in_blocks(RuleContext& ctx, const physics::Aabb& box) { return inside_blocks(ctx, box); }

// The kinds that bubble columns push as they move, before their speed is
// damped; the others at the end of their tick (inside_blocks). Items and
// falling blocks do it themselves (growth::ride_bubbles).
static bool lifted_on_the_way(const Entity& e) noexcept {
    return e.kind == EntityKind::experience_orb || e.kind == EntityKind::primed_tnt || e.kind == EntityKind::minecart;
}

bool move_entity(RuleContext& ctx, Vec3& position, Vec3& velocity, Vec3 movement, double width, double height, const Entity* self,
                 Vec3* moved) {
    if (self && live(ctx))
        if (const auto drag = held_back(ctx, *self, physics::box_at(position, width, height)); drag != CreatureDrag::none) {
            movement = animal::creature_displacement(drag, movement);
            velocity = {};
        }
    const auto start = position;
    const bool walks = self && ctx.bundle().rules->id == contracts::portal_rules && ground_climber(*self);
    const auto reach = walks ? climbing_step(*self) : 0.f;
    Vec3 made{};
    const bool landed = move_body(ctx,position,velocity,movement,width,height,self,&made,reach);
    if (moved) *moved = made;
    if (self && live(ctx) && lifted_on_the_way(*self))
        lift_in_columns(ctx, self->kind == EntityKind::minecart ? position : start, position, velocity, width, height, true);
    if (landed && self && live(ctx))
        if (const auto on = ground_cell(ctx, physics::box_at(position, width, height), position, made, true, 1.0e-5);
            ctx.world().contains_y(on.y)) {
            const auto floor = ctx.block(on);
            if (vibration::sensor(floor)) {
                if (made != Vec3{}) vibration::stepped(ctx, on, *self, position);
            }
            // Also under what lies still: an item tries to move every fourth tick (ore_dust).
            else if (floor.is(BlockType::other)) light_ore(ctx, on, floor);
        }
    // Honey and soul sand slow what moves in or on them: the block at its
    // feet, or the one half a block below, in the column that holds it up
    // (items and primed TNT observed), but not under water or, with the v15
    // rules, a bubble column (items_bubbles_diagonal).
    const auto read = [&](BlockPos cell) { return ctx.world().contains_y(cell.y) ? ctx.block(cell) : blocks::air(); };
    const auto here = read(contracts::block_of(position));
    const bool water = here.is(BlockType::water) || (live(ctx) && is_bubble_column(here));
    float f = water ? 1.0f : speed_factor(here);
    if (f == 1.0f && !water)
        f = speed_factor(read(ground_cell(ctx, physics::box_at(position, width, height), position, made, landed, floor_reach(ctx, self))));
    if (self && self->footsteps.traction) f = 1.f;
    velocity = {velocity.x * static_cast<double>(f), velocity.y, velocity.z * static_cast<double>(f)};
    return landed;
}

std::optional<BlockPos> supporting_block(RuleContext& ctx, const physics::Aabb& box, Vec3 position, Vec3 moved) {
    const physics::Aabb under{box.min_x, box.min_y - 1.0e-6, box.min_z, box.max_x, box.min_y, box.max_z};
    auto at = shapes(ctx);
    // At an integral height the two nearest layers tie, and the lower
    // wins. Away from horizontal ties no other cell can beat a hit here.
    // Leave even near ties to the original squared-distance comparison.
    const auto feet = contracts::block_of(position);
    if (position.y == feet.y && box.min_y == position.y &&
        std::abs(position.x - (feet.x + .5)) < .5 - physics::epsilon &&
        std::abs(position.z - (feet.z + .5)) < .5 - physics::epsilon) {
        const auto below = feet.relative(Direction::down);
        for (const auto& b : at(below))
            if (physics::world_box(below, b).intersects(under)) return below;
    }
    // The nearest to the entity's position (ties: the lowest, then by z, then x).
    const auto find = [&](const physics::Aabb& area) -> std::optional<BlockPos> {
        std::optional<BlockPos> best;
        double nearest = std::numeric_limits<double>::max();
        // Support needs only the cell of a hit. Movement still keeps all
        // the boxes of every intersecting shape for axis clipping.
        physics::for_each_cell(area, [&](BlockPos p) {
            if (std::ranges::none_of(at(p), [&](const auto& b) { return physics::world_box(p, b).intersects(area); })) return;
            const double dx = p.x + 0.5 - position.x, dy = p.y + 0.5 - position.y, dz = p.z + 0.5 - position.z;
            const double d = dx * dx + dy * dy + dz * dz;
            const auto key = [](BlockPos p) { return std::tuple{p.y, p.z, p.x}; };
            if (d < nearest || (d == nearest && key(p) < key(*best))) {
                best = p;
                nearest = d;
            }
        });
        return best;
    };
    if (auto found = find(under)) return found;
    if (moved.x == 0.0 && moved.z == 0.0) return std::nullopt;
    return find(under.move(-moved.x, 0.0, -moved.z));
}

BlockPos ground_cell(RuleContext& ctx, const physics::Aabb& box, Vec3 position, Vec3 moved, bool landed, double depth) {
    auto cell = contracts::block_of(Vec3{position.x, position.y - depth, position.z});
    if (landed && live(ctx))
        if (const auto support = supporting_block(ctx, box, position, moved)) {
            cell.x = support->x;
            cell.z = support->z;
        }
    return cell;
}

bool honey_slide(RuleContext& ctx, Vec3 position, Vec3& velocity, double width, double height, bool on_ground) {
    if (on_ground) return false;
    constexpr double drag = static_cast<double>(0.98f);
    const double w = velocity.y / drag + 0.08;
    if (w >= -0.08) return false;
    const auto box = physics::box_at(position, width, height);
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    const double reach = 0.4375 + width / 2.0;
    for (auto z = cell(box.min_z); z <= cell(box.max_z); ++z)
        for (auto y = cell(box.min_y); y <= cell(box.max_y); ++y)
            for (auto x = cell(box.min_x); x <= cell(box.max_x); ++x) {
                if (!ctx.world().contains_y(y) || !ctx.block({x, y, z}).is(BlockType::honey_block)) continue;
                if (position.y > y + 0.9375 - 1.0e-7) continue;
                if (std::abs(x + 0.5 - position.x) + 1.0e-7 <= reach && std::abs(z + 0.5 - position.z) + 1.0e-7 <= reach) continue;
                if (w < -0.13) {
                    const double d = -0.05 / w;
                    velocity.x *= d;
                    velocity.z *= d;
                }
                velocity.y = (-0.05 - 0.08) * drag;
                return true;
            }
    return false;
}

bool slide_on_honey(RuleContext& ctx, const Entity& e, Vec3 from, Vec3 to, Vec3& velocity, double width, double height, bool in_move) {
    if (e.on_ground || !live(ctx)) return false;
    constexpr double drag = static_cast<double>(0.98f);
    const double reach = 0.4375 + width / 2.0;
    const bool small = e.kind == EntityKind::item || e.kind == EntityKind::experience_orb || e.kind == EntityKind::arrow;
    bool slid = false;
    const auto touch = [&](BlockPos p, BlockState s) {
        if (!s.is(BlockType::honey_block) || to.y > p.y + 0.9375 - 1.0e-7) return;
        const double w = velocity.y / drag + 0.08;
        if (w >= -0.08 || (std::abs(p.x + 0.5 - to.x) + 1.0e-7 <= reach && std::abs(p.z + 0.5 - to.z) + 1.0e-7 <= reach)) return;
        if (w < -0.13) {
            const double d = -0.05 / w;
            velocity.x *= d;
            velocity.z *= d;
        }
        velocity.y = (-0.05 - 0.08) * drag;
        if (!small) {
            (void)ctx.random_int(5);
            (void)ctx.random_int(5);
        }
        slid = true;
    };
    if (in_move) cells_moved_through(ctx, from, to, width, height, touch);
    else cells_reached(ctx, from, to, width, height, touch);
    return slid;
}

// Orbs land on boats too (boats_over_items).
static bool orb_on_boat(const RuleContext& ctx, const Entity& mover, const Entity& other) {
    return mover.kind == EntityKind::experience_orb && other.kind == EntityKind::boat && live(ctx);
}

// A body that blocks do not stop still ends at the world's edge and at columns
// that are not there.
static Vec3 through(RuleContext& ctx, Vec3 from, Vec3 to) {
    if (contracts::within_border(to)) {
        const auto column = contracts::chunk_of(contracts::block_of(to));
        if (column == contracts::chunk_of(contracts::block_of(from)) || ctx.chunk_generation(column)) return to;
    }
    return {from.x, to.y, from.z};
}

static bool is_bed(BlockState s) { return block_name(s).ends_with("_bed"); }

bool vehicle_collides(const Entity& mover, const Entity& other) noexcept {
    if (other.id == mover.id) return false;
    const bool vehicle = mover.kind == EntityKind::boat || mover.kind == EntityKind::minecart;
    if (vehicle) return other.kind == EntityKind::boat || other.kind == EntityKind::minecart;
    const bool solid_mover = mover.kind == EntityKind::item || mover.kind == EntityKind::primed_tnt || mover.kind == EntityKind::falling_block;
    return solid_mover && other.kind == EntityKind::boat;
}

bool move_entity_by(RuleContext& ctx, Vec3& position, Vec3& velocity, Vec3 movement, double width, double height, const Entity* self,
                    Vec3* moved, std::optional<BlockPos> mover) {
    // An item on its way out of a block goes through them (arms_draw_back).
    if (self && self->kind == EntityKind::item && self->passing.on && live(ctx)) {
        position = through(ctx, position, {position.x + movement.x, position.y + movement.y, position.z + movement.z});
        if (moved) *moved = {};
        return self->on_ground;
    }
    // Webs and powder snow hold back these moves too (webs_in_passing).
    if (self && live(ctx))
        if (const auto drag = held_back(ctx, *self, physics::box_at(position, width, height)); drag != CreatureDrag::none) {
            movement = animal::creature_displacement(drag, movement);
            velocity = {};
        }
    // External displacement (notably a piston stroke) cannot initiate a climb.
    return move_body(ctx,position,velocity,movement,width,height,self,moved,0.f,{},mover);
}

// The world border as a moving body meets it (both official servers,
// measured with edges at 10, 10.4 and 10.5 and bodies 0.25 to 4 wide): its
// edges rounded outward to whole blocks. It stops a body that lies inside on
// both axes, also one that touches it. One that crosses it moves freely.
static void add_border(RuleContext& ctx, const physics::Aabb& body, const physics::Aabb& swept, std::vector<physics::Aabb>& walls) {
    const auto edge = ctx.border();
    const double west = std::floor(edge.min_x), north = std::floor(edge.min_z), east = std::ceil(edge.max_x), south = std::ceil(edge.max_z);
    const auto inside = [&](const physics::Aabb& b, double slack) {
        return b.min_x >= west - slack && b.max_x <= east + slack && b.min_z >= north - slack && b.max_z <= south + slack;
    };
    if (inside(swept, 0) || !inside(body, 1.0e-7)) return;
    constexpr double far = 1.0e9;
    walls.push_back({-far, -far, -far, west, far, far});
    walls.push_back({east, -far, -far, far, far, far});
    walls.push_back({-far, -far, -far, far, far, north});
    walls.push_back({-far, -far, south, far, far, far});
}

static bool move_body(RuleContext& ctx, Vec3& position, Vec3& velocity, Vec3 movement, double width, double height,
                      const Entity* self, Vec3* moved, float reach, std::optional<BlockPos> support,
                      std::optional<BlockPos> mover) {
    // A wind charge's box starts below its position.
    auto box = physics::box_at(position,width,height);
    if (self && self->wind_charge() && live(ctx)) box = box.move(0, -.15, 0);
    Vec3 done = movement;
    bool stepped = false;
    if (movement.x != 0.0 || movement.y != 0.0 || movement.z != 0.0) {
        const auto lip = self && self->kind == EntityKind::strider ? std::optional{box.min_y} : std::nullopt;
        const auto obstacles = [&](physics::Aabb area) {
            // On an incline the raised rail rests on this block. The
            // cart's extremity can overlap it while its centre climbs.
            auto at = shapes(ctx, lip, snow_floor(ctx, self), mover, reach > 0 ? std::optional{box.min_y} : std::nullopt);
            auto result = physics::movement_boxes(area, at, support);
            add_border(ctx, box, area, result);
            if (self) {
                std::vector<physics::Aabb> entities;
                const auto near = area.inflate(1.e-7,1.e-7,1.e-7);
                // Vehicles meet each other and creatures; items, orbs, TNT and
                // falling blocks meet boats, and other bodies nothing.
                const bool meets = self->kind == EntityKind::item || self->kind == EntityKind::experience_orb ||
                                   self->kind == EntityKind::primed_tnt || self->kind == EntityKind::falling_block;
                for (const auto id : self->is_vehicle() ? entities_intersecting(ctx, near) :
                                     meets ? boats_meeting(ctx, near) : std::vector<EntityId>{})
                    if (const auto* other = ctx.peek_entity(id); other && (vehicle_collides(*self,*other) || orb_on_boat(ctx,*self,*other) || boats::stops(ctx,*self,*other)))
                        entities.push_back(entity_box(*other));
                result.insert(result.begin(),entities.begin(),entities.end());
            }
            return result;
        };
        done = physics::collide_with(movement,box,obstacles(box.expand_towards(movement.x,movement.y,movement.z)));
        const bool landed = done.y != movement.y && movement.y < 0.;
        if (self && reach > 0 && (self->on_ground || landed) &&
            (done.x != movement.x || done.z != movement.z)) {
            const auto base = landed ? box.move(0,done.y,0) : box;
            auto area = base.expand_towards(movement.x,reach,movement.z);
            if (!landed) area = area.expand_towards(0,-1.e-5,0);
            const auto boxes = obstacles(area);
            std::vector<float> heights;
            for (const auto& obstacle : boxes)
                for (const auto y : {obstacle.min_y,obstacle.max_y}) {
                    const auto rise = static_cast<float>(y-base.min_y);
                    // At the height it has, too: it crosses a gap narrower
                    // than its step without falling in (a cauldron, nav_cost).
                    if (rise >= 0 && rise <= reach && rise != static_cast<float>(done.y)) heights.push_back(rise);
                }
            std::ranges::sort(heights);
            heights.erase(std::unique(heights.begin(),heights.end()),heights.end());
            const auto horizontal = [](Vec3 v){return v.x*v.x+v.z*v.z;};
            for (const auto rise : heights) {
                auto candidate = physics::collide_with({movement.x,rise,movement.z},base,boxes);
                if (horizontal(candidate) <= horizontal(done)) continue;
                if (landed) candidate.y += done.y;
                done = candidate;
                stepped = true;
                break;
            }
        }
    }
    const double made = done.x * done.x + done.y * done.y + done.z * done.z;
    const double wanted = movement.x * movement.x + movement.y * movement.y + movement.z * movement.z;
    if (made > 1.0e-7 || wanted - made < 1.0e-7) position = {position.x + done.x, position.y + done.y, position.z + done.z};
    if (moved) *moved = done;
    const bool landed = stepped || (done.y != movement.y && movement.y < 0.0);
    // A horizontal component stops only when the collision shortened it by
    // 1e-5 or more (both official servers keep primed TNT's last 5e-8 of
    // speed while a shorter move is dropped).
    constexpr double horizontal = 1.0e-5f;
    if (std::abs(done.x - movement.x) >= horizontal) velocity.x = 0.0;
    if (std::abs(done.z - movement.z) >= horizontal) velocity.z = 0.0;
    if (done.y != movement.y) {
        // A slime block under the entity sends it back up at 80% of the
        // speed it landed with (minecraft.wiki "Slime Block"; observed for
        // items), a bed at 66% of that; anything else stops it. Living
        // things keep all of it (floor_edges, items_on_shapes, lift_kinds).
        const auto under = ground_cell(ctx, physics::box_at(position, width, height), position, done, landed, 0.2);
        const auto floor = ctx.world().contains_y(under.y) ? ctx.block(under) : blocks::air();
        const bool slime = landed && floor.is(BlockType::slime_block);
        const bool bed = landed && live(ctx) && is_bed(floor);
        // Over either, one that hits a ceiling keeps its speed (carried_machines).
        const bool rising = !landed && velocity.y >= 0.0 && live(ctx) && (floor.is(BlockType::slime_block) || is_bed(floor));
        const double back = self && living(*self) && live(ctx) ? 1.0 : 0.8;
        velocity.y = velocity.y < 0.0 && (slime || bed) ? -velocity.y * (bed ? static_cast<double>(.66f) : 1.0) * back : rising ? velocity.y : 0.0;
        // Landed on it with less than 0.1 of vertical speed left, the entity
        // also loses horizontal speed: it keeps 0.4 plus a fifth of that
        // speed (both official servers; slime_landing).
        // Creatures with a ground body lose it at the end of their turn (hostile.cpp).
        if (slime && std::abs(velocity.y) < 0.1 && !(self && self->has_ground_body() && !self->fish_family() && live(ctx))) {
            const double keep = 0.4 + std::abs(velocity.y) * 0.2;
            velocity.x *= keep;
            velocity.z *= keep;
        }
    }
    return landed;
}
} // namespace detail

namespace {
using detail::water_at;

// Items that may merge: not of the ages and pickup delays meaning "never".
bool mergeable(const Entity& e) {
    return e.kind == EntityKind::item && e.item().pickup_delay != item_pickup_never && e.item().age != item_age_never;
}
// Stacks that merge into one: the same kind, and together within the limit
// (40 and 40 redstone stay apart, 60 and 4 stone merge; unstackable items
// never merge).
bool stacks_merge(const ItemStack& a, const ItemStack& b) {
    return a.same_kind(b) && a.count + b.count <= items::max_stack(a);
}

// `from` joins `into`: its count, the younger age and the longer pickup
// delay; `from` is removed.
void absorb(RuleContext& ctx, EntityId into_id, EntityId from_id) {
    auto* into = ctx.entity(into_id);
    auto* from = ctx.entity(from_id);
    const auto before = into->item().stack;
    into->item().stack.count = static_cast<std::uint8_t>(into->item().stack.count + from->item().stack.count);
    into->item().age = std::min(into->item().age, from->item().age);
    into->item().pickup_delay = std::max(into->item().pickup_delay, from->item().pickup_delay);
    ctx.record(TraceKind::entity_stack_changed, contracts::block_of(into->position), into_id.value, contracts::pack_stack(before),
               contracts::pack_stack(into->item().stack));
    ctx.record(TraceKind::entity_removed, contracts::block_of(from->position), from_id.value, static_cast<std::uint64_t>(RemovalReason::merged));
    ctx.remove_entity(from_id);
}

// Merges an item with the items whose boxes reach within half a block of it
// horizontally (none above or below it), in ascending id order: it takes in
// a smaller stack and joins any other. Returns whether it still exists.
bool merge_with_neighbours(RuleContext& ctx, EntityId id) {
    const auto* self = ctx.peek_entity(id);
    if (!self || !mergeable(*self)) return self != nullptr;
    for (const auto other : detail::entities_intersecting(ctx, detail::entity_box(*self).inflate(0.5, 0.0, 0.5))) {
        if (other == id) continue;
        const auto* a = ctx.peek_entity(id);
        const auto* b = ctx.peek_entity(other);
        if (!b || !mergeable(*b) || a->item_owner() != b->item_owner() ||
            !stacks_merge(a->item().stack, b->item().stack)) continue;
        if (b->item().stack.count < a->item().stack.count) {
            absorb(ctx, id, other);
        } else {
            absorb(ctx, other, id);
            return false;
        }
    }
    return true;
}

// Hoppers in the cells an item's box overlaps take it, the first in cell
// order; returns whether the item was taken whole.
bool enter_hoppers(RuleContext& ctx, EntityId id) {
    const auto* e = ctx.peek_entity(id);
    const auto box = detail::entity_box(*e).deflate(1.0e-7);
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    for (auto x = cell(box.min_x); x <= cell(box.max_x); ++x)
        for (auto y = cell(box.min_y); y <= cell(box.max_y); ++y)
            for (auto z = cell(box.min_z); z <= cell(box.max_z); ++z) {
                const contracts::BlockPos p{x, y, z};
                if (!ctx.world().contains_y(p.y) || !ctx.block(p).is(BlockType::hopper)) continue;
                if (detail::hopper_takes_item(ctx, p, id)) return true;
            }
    return false;
}

void run_item(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    if (e.item().pickup_delay > 0 && e.item().pickup_delay != item_pickup_never) --e.item().pickup_delay;
    const auto ticks = e.tick_count;
    // Burning first: 1 when its fire ticks are a multiple of 20, out of lava;
    // on 1.21.4 lava then hurts it, but in its first tick (entities_in_lava).
    // In both releases an item resistant to direct fire never ignites.
    // Narrower lava or burning tags prevent only their own damage.
    const bool resistant = detail::item_resists(ctx, e.item().stack, "minecraft:in_fire");
    double lava_depth = 0.0;
    const bool lava = detail::in_lava(ctx, detail::entity_box(e), &lava_depth);
    const bool summoned = e.item().command_summon;
    const bool legacy_summon = summoned && ctx.bundle().protocol == 769;
    const auto water = water_at(ctx, detail::entity_box(e));
    const bool wet = water.inside;
    // In a fire-to-water transfer 1.21.4 clears the burn first.
    if (wet && (!summoned || legacy_summon)) e.item().fire = 0;
    int burnt = 0;
    if (e.item().fire > 0) {
        if (resistant) {
            const bool clear = ctx.bundle().protocol == 772 && ctx.bundle().rules->id == contracts::portal_rules;
            e.item().fire = clear ? 0 : std::max(0, e.item().fire - 4);
        } else {
            if (e.item().fire % 20 == 0 && !lava && !detail::item_resists(ctx, e.item().stack, "minecraft:on_fire")) ++burnt;
            --e.item().fire;
        }
    }
    if (ctx.bundle().rules->lava == contracts::LavaContact::tick_start && ticks > 1 && lava && !resistant) {
        if (!detail::item_resists(ctx, e.item().stack, "minecraft:lava")) burnt += 4;
        e.item().fire = std::max(e.item().fire, 300);
    }
    if (wet && summoned && !legacy_summon) e.item().fire = 0;
    if (detail::hurt_item(ctx, id, burnt)) return;
    const auto start = e.position;
    auto v = e.velocity;
    auto p = e.position;
    // Currents push before the move and after it. An item more than 0.1 deep
    // floats up by 0.0005 a tick (while slower than 0.06) and loses 1% of its
    // horizontal speed, instead of falling; more than 0.1 deep in lava it
    // floats as slowly and loses 5% (entities_in_lava).
    if (water.inside) {
        e.fall_distance = 0.0; // water breaks the fall
        v = {v.x + water.push.x, v.y + water.push.y, v.z + water.push.z};
        if (water.depth > 0.1) {
            constexpr double drag = 0.99f, rise = 0.0005f;
            v = {v.x * drag, v.y + (v.y < 0.06 ? rise : 0.0), v.z * drag};
        } else if (!e.item().no_gravity) {
            v.y -= gravity;
        }
    } else if (lava && lava_depth > 0.1) {
        constexpr double drag = 0.95f, rise = 0.0005f;
        v = {v.x * drag, v.y + (v.y < static_cast<double>(0.06f) ? rise : 0.0), v.z * drag};
    } else if (!e.item().no_gravity) {
        v.y -= gravity;
    }
    // Inside a block it moves out of it, through blocks, keeping whether it
    // was on the ground; a push alone does not make an item at rest move.
    const auto box = detail::entity_box(e);
    const bool inside = inside_blocks(ctx, box);
    if (inside) move_out(ctx, e, box, v);
    e.passing.on = inside;
    const bool moves = !(e.on_ground && v.x * v.x + v.z * v.z <= 1.0e-5 && (ticks + id.value) % 4 != 0);
    if (moves) {
        Vec3 moved{};
        if (inside) {
            p = detail::through(ctx, p, {p.x + v.x, p.y + v.y, p.z + v.z});
            moved = v;
        } else {
            e.on_ground = detail::move_entity(ctx, p, v, item_size, item_size, &e, &moved);
            detail::entity_fell(ctx, e, p, moved, e.on_ground);
            if (live(ctx)) (void)detail::slide_on_honey(ctx, e, start, p, v, item_size, item_size, true);
            else detail::honey_slide(ctx, p, v, item_size, item_size, e.on_ground);
        }
        if (live(ctx)) detail::growth::ride_bubbles(ctx, start, p, item_size, v.y);
        float f = 0.98f;
        if (e.on_ground) f = slipperiness(ctx.block(detail::ground_cell(ctx, physics::box_at(p, item_size, item_size), p, moved, true, live(ctx) ? detail::floor_reach(ctx, &e) : 0.5000001))) * 0.98f;
        v = {v.x * static_cast<double>(f), v.y * 0.98, v.z * static_cast<double>(f)};
        if (e.on_ground && v.y < 0.0) v.y *= -0.5;
    }
    const auto water_after = moves ? water_at(ctx, physics::box_at(p, item_size, item_size)) : water;
    if (water_after.inside)
        v = {v.x + water_after.push.x, v.y + water_after.push.y, v.z + water_after.push.z};
    e.velocity = v;
    if (p != start) {
        const auto from = contracts::chunk_of(contracts::block_of(start));
        const auto to = contracts::chunk_of(contracts::block_of(p));
        if (from != to)
            ctx.record(TraceKind::entity_changed_chunk, contracts::block_of(p), id.value, contracts::pack_chunk(from), contracts::pack_chunk(to));
        ctx.relocate_entity(id, p); // `e` must not be used after relocation.
    }
    if (moves) {
        // Plates and buttons in the cells its box reaches react to the move;
        // cacti there hurt it.
        if (const auto* self = ctx.peek_entity(id)) detail::entity_inside(ctx, *self);
        if (detail::cactus_hurts(ctx, id)) return;
        // Fire its box reaches hurts it and sets it burning; so does lava on
        // 1.21.8 (items_in_fire, entities_in_lava).
        if (auto* self = ctx.entity(id); self && (!resistant || summoned)) {
            int damage = 0;
            const auto box = detail::entity_box(*self);
            const int fire = detail::fire_contact(ctx, box);
            if (fire >= 0 && !resistant) {
                damage += fire;
                self->item().fire = std::max(self->item().fire, 160);
            }
            // One rising out of lava still meets the lava of the cell it ends
            // in on its way (inside_blocks_b).
            auto swept = box;
            if (live(ctx) && start.y < box.min_y) swept.min_y = std::max(start.y, std::floor(box.min_y));
            if (!resistant && ctx.bundle().rules->lava == contracts::LavaContact::after_move && detail::in_lava(ctx, swept)) {
                if (!detail::item_resists(ctx, self->item().stack, "minecraft:lava")) damage += 4;
                self->item().fire = std::max(self->item().fire, 300);
            }
            // Contact is a movement effect, including an unobstructed
            // zero-distance move. An item pushed out of a wall skips it.
            // A cauldron neither adds buoyancy nor suppresses a due burn.
            bool boiled{};
            const auto feet = self->position;
            if (!resistant && !inside && ctx.bundle().rules->id == contracts::portal_rules) {
                const auto vessel = detail::cauldron_contact(ctx, box, self->item().fire > 0, true, start);
                if (vessel.extinguished) self->item().fire = ctx.bundle().protocol == 769 ? -1 : 0;
                if (vessel.in_lava) {
                    if (!detail::item_resists(ctx, self->item().stack, "minecraft:lava")) {
                        boiled = self->item().health > damage;
                        damage += 4;
                    }
                    self->item().fire = std::max(self->item().fire, 300);
                }
            }
            if (legacy_summon && fire < 0 && self->item().fire <= 0 && !detail::in_lava(ctx, box))
                self->item().fire = -1;
            if (summoned && water_after.inside) self->item().fire = 0;
            if (detail::hurt_item(ctx, id, damage)) {
                // Only a lethal lava hit plays the ambient sound. The
                // removed entity no longer supplies its sound position.
                if (boiled) {
                    using namespace contracts::cauldron_event;
                    ctx.record(TraceKind::cauldron_contact, contracts::block_of(feet), id.value, 0,
                               payload(Action::item_destroyed, feet));
                }
                return;
            }
        }
        // A stationary grounded item checks rain only on its movement phase.
        if (auto* drop = ctx.entity(id); drop && drop->item().fire > 0 &&
            detail::climate::rain_at(ctx, contracts::block_of(p)))
            drop->item().fire = ctx.bundle().protocol == 769 ? -1 : 0;
        if (enter_hoppers(ctx, id)) return;
    }
    const bool changed_block = contracts::block_of(start) != contracts::block_of(p);
    if ((ticks % 40 == 0 || (changed_block && ticks % 2 == 0)) && !merge_with_neighbours(ctx, id)) return;
    auto* self = ctx.entity(id);
    if (ctx.bundle().rules->id == contracts::portal_rules) detail::item_portal_turn(ctx, *self, start);
    if (self->item().age != item_age_never) ++self->item().age;
    if (self->item().age >= item_despawn_age) {
        ctx.record(TraceKind::entity_removed, contracts::block_of(self->position), id.value, static_cast<std::uint64_t>(RemovalReason::despawned));
        ctx.remove_entity(id);
    }
}

// ---- experience orbs -------------------------------------------------------
//
// Experience orbs, as both official servers run them without players near
// (checked against their traces of falling, sliding, resting, merging and
// floating orbs; minecraft.wiki "Experience orb"). Each tick:
// - the tick count goes up;
// - with its eye (0.425 above its feet) in water it floats up by 0.0005 a
//   tick (while slower than 0.06) and loses 1% of its horizontal speed,
//   whether the eye was in water decided where it was at the tick's start;
//   otherwise gravity takes 0.03 from the vertical velocity, but not inside
//   a block on 1.21.8 (OrbMotion::settling);
// - inside a block it moves out of it as items do (see "inside blocks"), on
//   1.21.8 only when its velocity would leave its box inside a block; it
//   still collides as it moves, also with the blocks around it;
// - it moves; its velocity is damped by 0.98 (the block's slipperiness
//   times 0.98 on the ground) in single precision, but on 1.21.4 its
//   vertical velocity by 0.98 in double precision (OrbMotion); on the ground
//   it bounces back at 0.4 of the speed it moved with (on 1.21.8 only when
//   that was faster than 0.03, else it keeps what the block left it: none,
//   or a slime block's bounce);
// - in the ticks whose tick count is 1 more than a multiple of 20 (its first
//   among them) it takes in the orbs of its experience whose ids are a
//   multiple of 40 apart from its own and whose boxes reach within half a
//   block of its own: their orbs join its own, it keeps the younger age;
// - its age goes up; at 6000 it is gone.
// The nearest player within 8 blocks draws it, and a player who touches it
// takes it (contracts::PickUp). Fire and lava hurt it as they hurt items (5
// health); lava in its cell makes it jump by its own random (seeded with
// its id, as the reference harness seeds it).
constexpr double orb_size = 0.5;
constexpr double orb_gravity = 0.03;
const double orb_eye = static_cast<double>(0.425f);

bool eye_in_water(RuleContext& ctx, Vec3 feet) {
    const double eye = feet.y + orb_eye;
    const auto cell = contracts::block_of(Vec3{feet.x, eye, feet.z});
    if (!ctx.world().contains_y(cell.y)) return false;
    const auto s = water_in(ctx, ctx.block(cell));
    if (!s.is(BlockType::water)) return false;
    const auto above = ctx.world().contains_y(cell.y + 1) ? water_in(ctx, ctx.block(cell.relative(Direction::up))) : blocks::air();
    return eye < static_cast<double>(static_cast<float>(cell.y) + fluid_height(s, above));
}

// Takes in the orbs this one may merge with (see above); ascending id order.
void merge_orbs(RuleContext& ctx, EntityId id) {
    const auto* self = ctx.peek_entity(id);
    if (!self) return;
    const auto area = detail::entity_box(*self).inflate(0.5, 0.5, 0.5);
    for (const auto other : detail::entities_intersecting(ctx, area)) {
        if (other == id) continue;
        const auto* o = ctx.peek_entity(other);
        const auto* me = ctx.peek_entity(id);
        if (!o || !me || o->kind != EntityKind::experience_orb || o->orb().experience != me->orb().experience) continue;
        const auto apart = other.value > id.value ? other.value - id.value : id.value - other.value;
        if (apart % 40 != 0) continue;
        const auto orbs = o->orb().orbs;
        const auto age = o->orb().age;
        const auto cell = contracts::block_of(o->position);
        ctx.record(TraceKind::entity_removed, cell, other.value, static_cast<std::uint64_t>(RemovalReason::merged));
        ctx.remove_entity(other);
        auto* into = ctx.entity(id);
        into->orb().orbs = static_cast<std::int32_t>(std::min<std::int64_t>(std::int64_t{into->orb().orbs} + orbs, INT32_MAX));
        into->orb().age = std::min(into->orb().age, age);
    }
}

void run_orb(RuleContext& ctx, EntityId id, Entity& e) {
    ++e.tick_count;
    // Lava its box reaches at the tick's start hurts it, also in its first tick.
    if (detail::in_lava(ctx, detail::entity_box(e)) && detail::hurt_item(ctx, id, 4)) return;
    const bool settling = ctx.bundle().rules->orbs == contracts::OrbMotion::settling;
    const auto start = e.position;
    auto v = e.velocity;
    auto p = e.position;
    // Inside a block it does not fall on 1.21.8 (OrbMotion::settling).
    const auto box = detail::entity_box(e);
    // Of a boat it is enough to touch it, as when it rests on one
    // (boats_over_items). The larger box finds every boat that the orb is
    // inside of, too.
    const auto in_or_on = [&](const physics::Aabb& b) { return inside_shapes(ctx, b) || inside_boat(ctx, b.inflate(2.0e-7, 2.0e-7, 2.0e-7)); };
    const bool inside = in_or_on(box);
    if (live(ctx) && e.fall_distance > 0. && water_at(ctx, box).inside) e.fall_distance = 0.;
    if (eye_in_water(ctx, p)) {
        constexpr double drag = 0.99f, rise = 0.0005f;
        // The live rules keep it from rising any faster, also in a column of
        // bubbles, which pushes it once more as it moves (bubble_columns).
        v = {v.x * drag, live(ctx) ? std::min(v.y + rise, static_cast<double>(0.06f)) : v.y + (v.y < 0.06 ? rise : 0.0), v.z * drag};
    } else if (!settling || !inside) {
        if (!e.extra(EntityExtras::weightless)) v.y -= orb_gravity;
    }
    // Lava in its cell makes it jump: up by 0.2 and sideways by the
    // difference of two of its own random's floats times 0.2, on each axis,
    // in single precision.
    if (const auto cell = contracts::block_of(p); ctx.world().contains_y(cell.y) && is_lava(ctx.block(cell))) {
        auto r = detail::own_random(e);
        const auto sideways = [&r] {
            const float first = r.next_float();
            return (first - r.next_float()) * 0.2f;
        };
        const float dx = sideways();
        const float dz = sideways();
        v = {static_cast<double>(dx), static_cast<double>(0.2f), static_cast<double>(dz)};
        detail::keep_random(e, r);
    }
    // Inside a block it moves out of it (still colliding as it moves); on
    // 1.21.8 only while its velocity would leave its box inside one.
    if (inside && (!settling || in_or_on(box.move(v)))) move_out(ctx, e, box, v);
    // The nearest player within 8 blocks draws it toward the middle of their
    // body, the more the nearer they are (not compared tick by tick).
    if (const auto player = ctx.nearest_player(p, 8.0)) {
        const Vec3 to{player->position.x - p.x, player->position.y + static_cast<double>(player::tall(1.62f, ctx.player_pose(player->player))) / 2.0 - p.y, player->position.z - p.z};
        const double length = std::sqrt(to.x * to.x + to.y * to.y + to.z * to.z);
        if (length > 0.0 && length < 8.0) {
            const double pull = (1.0 - length / 8.0) * (1.0 - length / 8.0) * 0.1;
            v = {v.x + to.x / length * pull, v.y + to.y / length * pull, v.z + to.z / length * pull};
        }
    }
    const double fall = v.y;
    Vec3 moved{};
    e.on_ground = detail::move_entity(ctx, p, v, orb_size, orb_size, &e, &moved);
    // Its fall counts for the powder snow it lands on (snow_catches).
    if (live(ctx)) detail::entity_fell(ctx, e, p, moved, e.on_ground);
    (void)detail::slide_on_honey(ctx, e, start, p, v, orb_size, orb_size, true);
    float f = 0.98f;
    if (e.on_ground) f = slipperiness(ctx.block(detail::ground_cell(ctx, physics::box_at(p, orb_size, orb_size), p, moved, true, live(ctx) ? detail::floor_reach(ctx, &e) : 0.5000001))) * 0.98f;
    v = {v.x * static_cast<double>(f), settling ? v.y * static_cast<double>(f) : v.y * 0.98, v.z * static_cast<double>(f)};
    if (e.on_ground && (!settling || fall < -orb_gravity)) v.y = fall * -0.4;
    e.velocity = v;
    if (p != start) {
        const auto from = contracts::chunk_of(contracts::block_of(start));
        const auto to = contracts::chunk_of(contracts::block_of(p));
        if (from != to)
            ctx.record(TraceKind::entity_changed_chunk, contracts::block_of(p), id.value, contracts::pack_chunk(from), contracts::pack_chunk(to));
        ctx.relocate_entity(id, p); // `e` must not be used after relocation.
    }
    // Fire its box reaches and lava hurt it.
    if (const auto* self = ctx.peek_entity(id)) {
        const auto box = detail::entity_box(*self);
        int damage = 0;
        if (const int fire = detail::fire_contact(ctx, box); fire >= 0) damage += fire;
        if (detail::hurt_item(ctx, id, damage)) return;
    }
    if (ctx.peek_entity(id)->tick_count % 20 == 1) merge_orbs(ctx, id);
    auto* self = ctx.entity(id);
    if (++self->orb().age >= orb_despawn_age) {
        ctx.record(TraceKind::entity_removed, contracts::block_of(self->position), id.value, static_cast<std::uint64_t>(RemovalReason::despawned));
        ctx.remove_entity(id);
    }
}
} // namespace

namespace detail {
LevelRandom own_random(const Entity& e) {
    if (e.seeded) return LevelRandom::from_state(e.own_random);
    LevelRandom r(static_cast<std::int64_t>(e.id.value));
    // An item has drawn two floats for its look when it was made.
    if (e.kind == EntityKind::item) {
        (void)r.next_float();
        (void)r.next_float();
    }
    return r;
}
LevelRandom beside_level(RuleContext& ctx) {
    const auto state = ctx.random_draws([](LevelRandom& level) { return level.state(); });
    return LevelRandom(static_cast<std::int64_t>((state ^ static_cast<std::uint64_t>(ctx.now())) * 0x9e3779b97f4a7c15u));
}
void keep_random(Entity& e, const LevelRandom& r) {
    e.seeded = true;
    e.own_random = r.state();
}

void award_experience(RuleContext& ctx, Vec3 at, std::int32_t amount, Vec3 outward) {
    // The orbs it comes in (minecraft.wiki "Experience orb"): the largest of
    // these values not above what is left, each in turn.
    static constexpr std::array<std::int32_t, 11> values{2477, 1237, 617, 307, 149, 73, 37, 17, 7, 3, 1};
    while (amount > 0) {
        const auto value = *std::ranges::find_if(values, [&](std::int32_t v) { return v <= amount; });
        amount -= value;
        // An orb of the value within half a block whose id is a draw of 40
        // more than a multiple of 40 takes it in; else a new orb comes.
        const auto slot = static_cast<std::uint64_t>(ctx.random_int(40));
        const physics::Aabb area{at.x - 0.5, at.y - 0.5, at.z - 0.5, at.x + 0.5, at.y + 0.5, at.z + 0.5};
        bool merged = false;
        for (const auto id : entities_intersecting(ctx, area)) {
            auto* o = ctx.entity(id);
            if (!o || o->kind != EntityKind::experience_orb || o->orb().experience != value || id.value % 40 != slot) continue;
            o->orb().orbs = static_cast<std::int32_t>(std::min<std::int64_t>(std::int64_t{o->orb().orbs} + 1, INT32_MAX));
            o->orb().age = 0;
            merged = true;
            break;
        }
        if (merged) continue;
        // A new orb's first motion comes from its own random (launch_orb);
        // outside the command phase its id, and so its motion, waits for the
        // commit.
        Entity e{EntityKind::experience_orb};
        e.position = at;
        e.orb().experience = value;
        const auto id = ctx.spawn_entity(e);
        auto* orb = ctx.entity(id);
        if (ctx.final_ids()) {
            launch_orb(*orb, ctx.bundle().rules->orbs);
            if (outward != Vec3{}) {
                // Bottle trials bound X and Z by .2 and Y by .4. Reflect
                // draws into the observed half-space without extra draws.
                auto& v = orb->velocity;
                v.y = 2 * v.y - 0.4;
                if (v.x * outward.x + v.y * outward.y + v.z * outward.z < 0)
                    v = {-v.x, -v.y, -v.z};
            }
        } else orb->orb().launch = true;
        record_spawn(ctx, id, *orb);
    }
}

static physics::Aabb natural_box(const Entity& e) {
    if (e.fish_family()) {
        const auto size = fish::dimensions(e.kind, e.fish());
        return physics::box_at(e.position, size.width, size.height);
    }
    if (const auto species = animal_species(e.kind)) {
        const auto size = *animal::dimensions(*species, e.animal().timers.age);
        return physics::box_at(e.position, size.width, size.height);
    }
    const auto& d = *entity_descriptor(e.kind);
    if (e.wind_charge()) {
        auto bottom = e.position;
        bottom.y -= .15;
        return physics::box_at(bottom, d.width, d.height);
    }
    if ((e.zombie_family() && e.zombie().baby) || (e.kind == EntityKind::villager && e.resident().age < 0))
        return physics::box_at(e.position, d.width * .5, d.height * .5);
    return physics::box_at(e.position, d.width, d.height);
}

physics::Aabb entity_box(const Entity& e) {
    if (e.exhibition()) {
        const auto& d = e.exhibit().object;
        if (e.kind == EntityKind::interaction) return physics::box_at(e.position,d.width,d.height);
        return physics::box_at(e.position,0.,0.);
    }
    if (e.hanging()) return walls::bounds(e);
    if (e.kind == EntityKind::shulker) return shell::bounds(e);
    if (e.slime_family() || e.kind == EntityKind::warden || equipped_kind(e.kind)) {
        const auto profile = ground_body(e);
        return physics::box_at(e.position, profile.width, profile.height);
    }
    if (e.kind == EntityKind::area_effect_cloud)
        return physics::box_at(e.position, e.area_cloud().radius * 2.f, .5f);
    const auto box = natural_box(e);
    const double size = creature_size(e);
    if (size == 1.) return box;
    const auto& at = e.position;
    const double reach = (box.max_x - box.min_x) * size * .5;
    return {at.x - reach, at.y, at.z - reach, at.x + reach, at.y + (box.max_y - at.y) * size, at.z + reach};
}

std::tuple<std::int32_t, std::uint32_t, std::uint32_t, std::uint64_t> section_order(const Entity& e) {
    const auto c = contracts::block_of(e.position);
    return {c.x >> 4, static_cast<std::uint32_t>(c.z >> 4) & 0x3FFFFFU, static_cast<std::uint32_t>(c.y >> 4) & 0xFFFFFU, e.id.value};
}

std::vector<EntityId> entities_in_section_order(RuleContext& ctx, std::vector<EntityId> ids, bool animals) {
    // Most force responses are outside the stationary timer model. Keep the
    // full geometry in read-only queries, including the adult bounds.
    if (!animals) std::erase_if(ids, [&](EntityId id) { return animal_species(ctx.peek_entity(id)->kind).has_value(); });
    std::ranges::sort(ids, {}, [&](EntityId id) { return section_order(*ctx.peek_entity(id)); });
    return ids;
}

std::vector<EntityId> all_in_section_order(RuleContext& ctx, std::vector<EntityId> ids) {
    return entities_in_section_order(ctx, std::move(ids), true);
}

namespace {
// Retain the original fixed-body cell bounds here. body_candidates
// handles the additional reach of slimes before the box check.
std::pair<BlockPos, BlockPos> body_cells(const physics::Aabb& area) {
    const auto cell = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
    return {{cell(area.min_x) - 1, cell(area.min_y) - 2, cell(area.min_z) - 1},
            // A wind charge's box starts 0.15 below its position (carry_honey_b).
            {cell(area.max_x) + 1, cell(area.max_y + .15), cell(area.max_z) + 1}};
}

// The same for kinds of one size, unless a creature is larger than its kind.
std::pair<BlockPos, BlockPos> fixed_cells(RuleContext& ctx, const physics::Aabb& area) {
    auto [low, high] = body_cells(area);
    if (ctx.has_scaled_bodies()) {
        low = {low.x - widest_reach, low.y - widest_height, low.z - widest_reach};
        high = {high.x + widest_reach, high.y, high.z + widest_reach};
    }
    return {low, high};
}

std::vector<EntityId> touching(RuleContext& ctx, std::vector<EntityId> ids, const physics::Aabb& area) {
    std::erase_if(ids, [&](EntityId id) {
        const auto* e = ctx.peek_entity(id);
        return !e || !entity_box(*e).intersects(area);
    });
    return ids;
}
} // namespace

std::vector<EntityId> entities_intersecting(RuleContext& ctx, const physics::Aabb& area) {
    const auto [low, high] = body_cells(area);
    return touching(ctx, body_candidates(ctx, low, high), area);
}

std::vector<EntityId> fixed_bodies_intersecting(RuleContext& ctx, const physics::Aabb& area) {
    const auto [low, high] = fixed_cells(ctx, area);
    return touching(ctx, ctx.entities_in_cells(low, high), area);
}

std::vector<EntityId> fixed_bodies_intersecting(RuleContext& ctx, const physics::Aabb& area, const std::function<bool(const Entity&)>& wanted) {
    const auto [low, high] = fixed_cells(ctx, area);
    std::vector<EntityId> ids;
    const auto collect = [&](const Entity& e) {
        if (wanted(e) && entity_box(e).intersects(area)) ids.push_back(e.id);
        return false;
    };
    (void)ctx.count_in_cells(low, high, 1, std::cref(collect));
    std::ranges::sort(ids);
    return ids;
}

std::vector<EntityId> villagers_intersecting(RuleContext& ctx, const physics::Aabb& area) {
    const auto [low, high] = fixed_cells(ctx, area);
    return touching(ctx, ctx.villagers_in_cells(low, high), area);
}
} // namespace detail

void launch_orb(Entity& orb, contracts::OrbMotion motion) {
    // A draw for its yaw, then up to 0.2 to each side and up to 0.4 up; 1.21.4
    // draws a double for the yaw and works sideways in single-precision
    // factors (OrbMotion::bouncing).
    auto r = detail::own_random(orb);
    double vx{}, vy{}, vz{};
    if (motion == contracts::OrbMotion::settling) {
        (void)r.next_float();
        vx = (r.next_double() * 0.2 - 0.1) * 2.0;
        vy = r.next_double() * 0.2 * 2.0;
        vz = (r.next_double() * 0.2 - 0.1) * 2.0;
    } else {
        (void)r.next_double();
        constexpr double fifth = 0.2f, tenth = 0.1f;
        vx = (r.next_double() * fifth - tenth) * 2.0;
        vy = r.next_double() * 0.2 * 2.0;
        vz = (r.next_double() * fifth - tenth) * 2.0;
    }
    orb.velocity = {vx, vy, vz};
    orb.orb().launch = false;
    detail::keep_random(orb, r);
}

namespace detail {
// At maturity the unobstructed box keeps its center. Constrain only
// the vertical adjustment, preserving X/Z and the owning column.
Vec3 mature_position(RuleContext& ctx, Vec3 feet, contracts::AnimalSpecies species) {
    const auto adult = *animal::dimensions(species, 0);
    const double height = adult.height;
    const double baby = height / 2;
    const auto area = physics::box_at(feet, adult.width, height).expand_towards(0, -baby, 0);
    double low = std::max(feet.y - baby, static_cast<double>(ctx.world().min_y));
    double high = feet.y;
    for (const auto& collider : physics::colliders(area, shapes(ctx))) {
        for (const auto& box : collider.boxes) {
            if (!box.intersects(area)) continue;
            if (box.max_y <= feet.y) low = std::max(low, box.max_y);
            else if (box.min_y >= feet.y + baby) high = std::min(high, box.min_y - height);
            else return feet; // A lateral obstruction needs a full movement model.
        }
    }
    if (low <= high) feet.y = std::clamp(feet.y - baby / 2, low, high);
    return feet;
}

} // namespace detail

std::optional<detail::mob_loot::Reward> detail::plan_eggs(RuleContext& ctx, const Entity& hen) {
    if (const auto* table = mob_loot::reward_table(ctx, "minecraft:gameplay/chicken_lay"))
        return mob_loot::reward(ctx, hen, *table);
    const auto variant = hen.animal().variant;
    const auto item = variant == ChickenVariant::cold ? items::blue_egg :
                      variant == ChickenVariant::warm ? items::brown_egg : items::egg;
    mob_loot::Reward eggs;
    eggs.drops.stacks.push_back({item, 1});
    return eggs;
}

void detail::lay_eggs(RuleContext& ctx, Vec3 position, std::uint64_t seed, const mob_loot::Reward& eggs) {
    eggs.publish(ctx);
    // Circuit derives a separate launch stream from the renewal. The
    // observed range does not identify the servers' random draw order.
    LevelRandom launch(static_cast<std::int64_t>(seed));
    for (const auto& stack : eggs.drops.stacks) {
        Entity drop;
        drop.position = position;
        drop.item().stack = stack;
        drop.item().pickup_delay = 10;
        drop.item().fire = ctx.bundle().schema.content_release == "1.21.4" ? -1 : 0;
        drop.item().rotation.yaw = launch.next_float() * 360.0f;
        drop.velocity = {launch.next_double() * 0.2 - 0.1, 0.2, launch.next_double() * 0.2 - 0.1};
        detail::keep_random(drop, launch);
        detail::record_spawn(ctx, ctx.spawn_entity(drop), drop);
    }
}

namespace {
void run_animal(RuleContext& ctx, EntityId id, Entity& e) {
    const auto species = *animal_species(e.kind);
    const auto& timers = e.animal().timers;
    const auto next = animal::advance({species, timers, e.own_random}).value();
    const auto start = e.position;
    const auto feet = timers.age == -1 ? detail::mature_position(ctx, start, species) : start;
    // Both target releases laid eggs under all four combinations of
    // doMobLoot and doEntityDrops. Commit the timer only after spawning.
    if (next.laid_egg) {
        auto eggs = detail::plan_eggs(ctx, e);
        if (!eggs || (eggs->drops.stacks.size() > 1 && !ctx.can_spawn_linked(eggs->drops.stacks.size()))) return;
        detail::lay_eggs(ctx, feet, next.after.random_state, *eggs);
    }
    if (feet != start) ctx.relocate_entity(id, feet);
    auto& current = *ctx.entity(id);
    current.animal().timers = next.after.timers;
    if (current.animal().player_credit) --current.animal().player_credit;
    current.own_random = next.after.random_state;
    // The older release damps the speed a slime block gave it (push_slime_a, lift_kinds_a).
    if (live(ctx) && ctx.bundle().protocol == 769 && current.velocity != Vec3{})
        current.velocity = {current.velocity.x * .98, current.velocity.y * .98, current.velocity.z * .98};
    current.last_tick = ctx.now();
    ++current.tick_count;
}

constexpr EntityDescriptor animal_descriptor(EntityKind kind, std::string_view name) {
    const auto adult = *animal::dimensions(*animal_species(kind), 0);
    // Sheep and chicken schema 7 adds normal-speed adult steering.
    // Sheep schema 10 adds a grazing clock independent of the coat flag.
    // Cattle, sheep and pigs can also retain a ground impact.
    // A configured cage is an independent origin, even in a world
    // without ambient population. Each species can retain arrow damage
    // and its partial immunity separately from ground and void damage.
    // Fixed profiles may retain an arrow wound, its residual impulse
    // and a burn clock without acquiring a walking origin. Effects
    // and recovery are distinct from the last successful hit. Optional
    // precision preserves fractional health and the protected hit amount.
    // Sheep schema 19 stores wool color independently of the sheared flag.
    // Each species can retain a zero-damage snowball impact (100).
    // Chicken schema 17 distinguishes hatchlings and climate variants.
    const std::uint8_t version = kind == EntityKind::cow ? 15 : kind == EntityKind::chicken ? 17 :
                                 kind == EntityKind::sheep ? 20 : 18;
    return {kind, name, version, adult.width, adult.height, run_animal,
            [](const Entity& a, const Entity& b) {
                return a.animal() == b.animal() && a.animal_fractions() == b.animal_fractions() &&
                       a.animal_effects() == b.animal_effects() && a.animal_attacker() == b.animal_attacker() &&
                       a.animal_effect_profile() == b.animal_effect_profile() && a.animal_traits() == b.animal_traits() &&
                       a.animal_display() == b.animal_display();
            }};
}
} // namespace

const EntityDescriptor* entity_descriptor(EntityKind k) noexcept {
    // Item schema 2 added saved angles (format 56). Schema 3 also
    // records command summons (format 59), independently of the angles.
    // Schemas 4 and 5 add portal state (62) and disabled gravity (64).
    // Schema 6 distinguishes a return from the End (65).
    // Schema 7 carries a Nether entry point and accepts cooldowns there (73).
    // Schema 8 carries the optional pickup recipient (96).
    constexpr auto ground = [](EntityKind kind, bool (*same)(const Entity&, const Entity&)) {
        const auto& mob = *ground_mob_profile(kind);
        return EntityDescriptor{kind, mob.type, 1, mob.width, mob.height, detail::run_hostile_mob, same};
    };
    constexpr auto same_ground = +[](const Entity& a, const Entity& b) {
        return a.mob() == b.mob() && a.animal_display() == b.animal_display() &&
               a.animal_effects() == b.animal_effects() && a.animal_attacker() == b.animal_attacker();
    };
    constexpr auto same_spider = +[](const Entity& a, const Entity& b) {
        return a.spider() == b.spider() && a.animal_display() == b.animal_display() &&
               a.animal_effects() == b.animal_effects() && a.animal_attacker() == b.animal_attacker();
    };
    constexpr auto same_fish = +[](const Entity& a, const Entity& b) {
        return a.fish() == b.fish() && a.animal_display() == b.animal_display() &&
               a.animal_effects() == b.animal_effects() && a.animal_attacker() == b.animal_attacker();
    };
    constexpr auto same_wall = +[](const Entity& a, const Entity& b) { return a.wall() == b.wall(); };
    constexpr auto still = +[](RuleContext&,EntityId,Entity& actor) {
        // Motion is part of the native record even though these actors
        // do not advance their position by that vector.
        if (actor.tick_count != UINT32_MAX) ++actor.tick_count;
    };
    constexpr auto equal_display = +[](const Entity& a,const Entity& b) { return a.exhibit() == b.exhibit(); };
    static constexpr EntityDescriptor descriptors[] = {
        {EntityKind::item, "minecraft:item", 8, item_size, item_size, run_item,
         [](const Entity& a, const Entity& b) {
             return a.item() == b.item() && a.item_owner() == b.item_owner() && a.item_thrower() == b.item_thrower();
         }},
        {EntityKind::falling_block, "minecraft:falling_block", 1, 0.98f, 0.98f, detail::run_falling_block,
         [](const Entity& a, const Entity& b) { return a.falling() == b.falling(); }},
        {EntityKind::primed_tnt, "minecraft:tnt", 1, 0.98f, 0.98f, detail::run_primed_tnt,
         [](const Entity& a, const Entity& b) { return a.tnt() == b.tnt(); }},
        {EntityKind::arrow, "minecraft:arrow", 3, 0.5, 0.5, detail::run_arrow,
         [](const Entity& a, const Entity& b) { return a.arrow() == b.arrow(); }},
        {EntityKind::snowball, "minecraft:snowball", 2, item_size, item_size, detail::run_throwable,
         [](const Entity& a, const Entity& b) { return a.snowball() == b.snowball(); }},
        {EntityKind::minecart, "minecraft:minecart", 1, 0.98f, 0.7f, detail::run_minecart,
         [](const Entity& a, const Entity& b) { return a.minecart() == b.minecart(); }},
        {EntityKind::boat, boat_types[0], 1, 1.375, 0.5625, detail::run_boat,
         [](const Entity& a, const Entity& b) { return a.boat() == b.boat(); }},
        {EntityKind::experience_orb, "minecraft:experience_orb", 1, orb_size, orb_size, run_orb,
         [](const Entity& a, const Entity& b) { return a.orb() == b.orb(); }},
        animal_descriptor(EntityKind::chicken, "minecraft:chicken"),
        animal_descriptor(EntityKind::cow, "minecraft:cow"),
        animal_descriptor(EntityKind::sheep, "minecraft:sheep"),
        animal_descriptor(EntityKind::pig, "minecraft:pig"),
        {EntityKind::egg, "minecraft:egg", 1, item_size, item_size, detail::run_throwable,
         [](const Entity& a, const Entity& b) { return a.egg() == b.egg(); }},
        {EntityKind::experience_bottle, "minecraft:experience_bottle", 1, item_size, item_size, detail::run_throwable,
         [](const Entity& a, const Entity& b) { return a.experience_bottle() == b.experience_bottle(); }},
        {EntityKind::ender_pearl, "minecraft:ender_pearl", 1, item_size, item_size, detail::run_throwable,
         [](const Entity& a, const Entity& b) { return a.ender_pearl() == b.ender_pearl(); }},
        {EntityKind::endermite, "minecraft:endermite", 2, .4f, .3f,
         detail::run_endermite,
         [](const Entity& a, const Entity& b) {
             return a.endermite() == b.endermite() && a.animal_effects() == b.animal_effects() &&
                    a.animal_attacker() == b.animal_attacker() && a.animal_effect_profile() == b.animal_effect_profile() &&
                    a.animal_display() == b.animal_display();
         }},
        {EntityKind::splash, "minecraft:splash_potion", 1, item_size, item_size,
         detail::run_throwable,
         [](const Entity& a, const Entity& b) { return a.splash() == b.splash(); }},
        {EntityKind::zombie, "minecraft:zombie", 1, .6f, 1.95f,
         detail::run_undead,
         [](const Entity& a, const Entity& b) { return a.zombie() == b.zombie() && a.animal_effects() == b.animal_effects(); }},
        {EntityKind::firework_rocket, "minecraft:firework_rocket", 1, item_size, item_size,
         detail::run_firework,
         [](const Entity& a, const Entity& b) { return a.rocket() == b.rocket(); }},
        {EntityKind::drowned, "minecraft:drowned", 1, .6f, 1.95f,
         detail::run_undead,
         [](const Entity& a, const Entity& b) { return a.drowned() == b.drowned() && a.animal_effects() == b.animal_effects(); }},
        {EntityKind::trident, "minecraft:trident", 1, .5f, .5f,
         detail::run_trident,
         [](const Entity& a, const Entity& b) { return a.trident() == b.trident(); }},
        {EntityKind::skeleton, "minecraft:skeleton", 1, .6f, 1.99f,
         detail::run_undead,
         [](const Entity& a, const Entity& b) { return a.skeleton() == b.skeleton() && a.animal_effects() == b.animal_effects(); }},
        {EntityKind::stray, "minecraft:stray", 1, .6f, 1.99f,
         detail::run_undead,
         [](const Entity& a, const Entity& b) { return a.skeleton() == b.skeleton() && a.animal_effects() == b.animal_effects(); }},
        {EntityKind::bogged, "minecraft:bogged", 1, .6f, 1.99f,
         detail::run_undead,
         [](const Entity& a, const Entity& b) { return a.skeleton() == b.skeleton() && a.animal_effects() == b.animal_effects(); }},
        {EntityKind::lightning_bolt, "minecraft:lightning_bolt", 1, 1.f, 128.f,
         detail::run_lightning,
         [](const Entity& a, const Entity& b) { return a.lightning() == b.lightning(); }},
        {EntityKind::zombified_piglin, "minecraft:zombified_piglin", 1, .6f, 1.95f,
         detail::run_undead,
         [](const Entity& a, const Entity& b) { return a.zombie() == b.zombie() && a.piglin() == b.piglin() && a.animal_effects() == b.animal_effects(); }},
        {EntityKind::cod, "minecraft:cod", 1, .5f, .3f, detail::run_fish, same_fish},
        {EntityKind::salmon, "minecraft:salmon", 1, .7f, .4f, detail::run_fish, same_fish},
        {EntityKind::tropical_fish, "minecraft:tropical_fish", 1, .5f, .4f, detail::run_fish, same_fish},
        {EntityKind::pufferfish, "minecraft:pufferfish", 1, .7f, .7f, detail::run_fish, same_fish},
        ground(EntityKind::creeper, [](const Entity& a, const Entity& b) {
            return a.creeper() == b.creeper() && a.animal_display() == b.animal_display() &&
                   a.animal_effects() == b.animal_effects() && a.animal_attacker() == b.animal_attacker();
        }),
        {EntityKind::area_effect_cloud, "minecraft:area_effect_cloud", 1, 5.f, .5f,
         detail::run_area_cloud,
         [](const Entity& a, const Entity& b) { return a.area_cloud() == b.area_cloud(); }},
        {EntityKind::fishing_bobber, "minecraft:fishing_bobber", 1, .25f, .25f,
         detail::run_fishing,
         [](const Entity& a, const Entity& b) { return a.fishing() == b.fishing(); }},
        ground(EntityKind::spider, same_spider),
        ground(EntityKind::cave_spider, same_spider),
        ground(EntityKind::silverfish, same_ground),
        ground(EntityKind::iron_golem, same_ground),
        ground(EntityKind::slime, same_ground),
        ground(EntityKind::magma_cube, same_ground),
        {EntityKind::husk, "minecraft:husk", 1, .6f, 1.95f,
         detail::run_undead,
         [](const Entity& a, const Entity& b) { return a.zombie() == b.zombie() && a.animal_effects() == b.animal_effects(); }},
        {EntityKind::wither_skeleton, "minecraft:wither_skeleton", 1, .7f, 2.4f,
         detail::run_undead,
         [](const Entity& a, const Entity& b) { return a.skeleton() == b.skeleton() && a.animal_effects() == b.animal_effects(); }},
        ground(EntityKind::enderman, same_ground),
        {EntityKind::end_crystal, "minecraft:end_crystal", 1, 2.f, 2.f,
         detail::tick_end_crystal,
         [](const Entity& a, const Entity& b) { return a.crystal() == b.crystal(); }},
        ground(EntityKind::warden, same_ground),
        {EntityKind::ender_dragon, "minecraft:ender_dragon", 1, 16.f, 8.f,
         detail::run_ender_dragon,
         [](const Entity& a, const Entity& b) { return a.dragon() == b.dragon(); }},
        {EntityKind::dragon_fireball, "minecraft:dragon_fireball", 1, 1.f, 1.f,
         detail::run_fireball,
         [](const Entity& a, const Entity& b) { return a.fireball() == b.fireball(); }},
        {EntityKind::small_fireball, "minecraft:small_fireball", 1, .3125f, .3125f,
         detail::run_fireball,
         [](const Entity& a, const Entity& b) { return a.fireball() == b.fireball(); }},
        {EntityKind::fireball, "minecraft:fireball", 1, 1.f, 1.f,
         detail::run_fireball,
         [](const Entity& a, const Entity& b) { return a.fireball() == b.fireball(); }},
        ground(EntityKind::blaze, same_ground),
        ground(EntityKind::ghast, same_ground),
        ground(EntityKind::witch, same_ground),
        ground(EntityKind::cat, same_ground),
        ground(EntityKind::villager, same_ground),
        {EntityKind::zombie_villager, "minecraft:zombie_villager", 1, .6f, 1.95f,
         detail::run_undead,
         [](const Entity& a, const Entity& b) {
             return a.zombie() == b.zombie() && a.resident() == b.resident() &&
                    a.animal_effects() == b.animal_effects();
         }},
        {EntityKind::ominous_item_spawner, "minecraft:ominous_item_spawner", 1, .25f, .25f,
         detail::run_ominous_item,
         [](const Entity& a, const Entity& b) { return a.ominous_item() == b.ominous_item(); }},
        ground(EntityKind::breeze, same_ground),
        {EntityKind::wind_charge, "minecraft:wind_charge", 1, .3125f, .3125f,
         detail::run_fireball,
         [](const Entity& a, const Entity& b) { return a.fireball() == b.fireball(); }},
        {EntityKind::breeze_wind_charge, "minecraft:breeze_wind_charge", 1, .3125f, .3125f,
         detail::run_fireball,
         [](const Entity& a, const Entity& b) { return a.fireball() == b.fireball(); }},
        ground(EntityKind::horse, same_ground),
        ground(EntityKind::armor_stand, same_ground),
        ground(EntityKind::camel, same_ground),
        ground(EntityKind::allay, same_ground),
        ground(EntityKind::hoglin, same_ground),
        ground(EntityKind::piglin, same_ground),
        ground(EntityKind::piglin_brute, same_ground),
        ground(EntityKind::zoglin, same_ground),
        ground(EntityKind::strider, same_ground),
        ground(EntityKind::donkey, same_ground),
        ground(EntityKind::mule, same_ground),
        ground(EntityKind::skeleton_horse, same_ground),
        ground(EntityKind::zombie_horse, same_ground),
        ground(EntityKind::llama, same_ground),
        ground(EntityKind::trader_llama, same_ground),
        {EntityKind::llama_spit, "minecraft:llama_spit", 1, .25f, .25f,
         detail::run_fireball,
         [](const Entity& a, const Entity& b) { return a.fireball() == b.fireball(); }},
        ground(EntityKind::happy_ghast, same_ground),
        ground(EntityKind::pillager, same_ground),
        ground(EntityKind::vindicator, same_ground),
        ground(EntityKind::evoker, same_ground),
        ground(EntityKind::ravager, same_ground),
        ground(EntityKind::vex, same_ground),
        ground(EntityKind::illusioner, same_ground),
        {EntityKind::evoker_fangs, "minecraft:evoker_fangs", 1, .5f, .8f,
         detail::fangs::turn, [](const Entity& a, const Entity& b) { return a.fangs() == b.fangs(); }},
        ground(EntityKind::wither, same_ground),
        ground(EntityKind::snow_golem, same_ground),
        ground(EntityKind::shulker, same_ground),
        ground(EntityKind::guardian, same_ground),
        ground(EntityKind::elder_guardian, same_ground),
        ground(EntityKind::phantom, same_ground),
        {EntityKind::wither_skull, "minecraft:wither_skull", 1, .3125f, .3125f,
         detail::run_fireball,
         [](const Entity& a, const Entity& b) { return a.fireball() == b.fireball(); }},
        {EntityKind::shulker_bullet, "minecraft:shulker_bullet", 1, .3125f, .3125f,
         detail::run_fireball,
         [](const Entity& a, const Entity& b) { return a.fireball() == b.fireball(); }},
        ground(EntityKind::bat, same_ground),
        ground(EntityKind::parrot, same_ground),
        ground(EntityKind::wolf, same_ground),
        ground(EntityKind::ocelot, same_ground),
        ground(EntityKind::turtle, same_ground),
        ground(EntityKind::squid, same_ground),
        ground(EntityKind::glow_squid, same_ground),
        ground(EntityKind::dolphin, same_ground),
        ground(EntityKind::axolotl, same_ground),
        ground(EntityKind::frog, same_ground),
        ground(EntityKind::tadpole, same_ground),
        ground(EntityKind::bee, same_ground),
        ground(EntityKind::armadillo, same_ground),
        ground(EntityKind::goat, same_ground),
        ground(EntityKind::panda, same_ground),
        ground(EntityKind::fox, same_ground),
        ground(EntityKind::rabbit, same_ground),
        ground(EntityKind::polar_bear, same_ground),
        ground(EntityKind::mooshroom, same_ground),
        ground(EntityKind::sniffer, same_ground),
        ground(EntityKind::wandering_trader, same_ground),
        {EntityKind::item_frame, "minecraft:item_frame", 1, .75f, .75f, detail::walls::turn, same_wall},
        {EntityKind::glow_item_frame, "minecraft:glow_item_frame", 1, .75f, .75f, detail::walls::turn, same_wall},
        {EntityKind::painting, "minecraft:painting", 1, 1.f, 1.f, detail::walls::turn, same_wall},
        {EntityKind::interaction, "minecraft:interaction", 1, 1., 1., still, equal_display},
        {EntityKind::marker, "minecraft:marker", 1, 0., 0., still, equal_display},
        {EntityKind::item_display, "minecraft:item_display", 1, 0., 0., still, equal_display},
        {EntityKind::block_display, "minecraft:block_display", 1, 0., 0., still, equal_display},
        {EntityKind::text_display, "minecraft:text_display", 1, 0., 0., still, equal_display},
        ground(EntityKind::giant, same_ground),
        ground(EntityKind::creaking, same_ground),
        {EntityKind::eye_of_ender,"minecraft:eye_of_ender",1,.25f,.25f,detail::eyes::turn,
            +[](const Entity& a,const Entity& b) {return a.eye() == b.eye();}},
    };
    static_assert(std::size(descriptors) == entity_kind_count - 1);
    const auto id = static_cast<unsigned>(k);
    return id && id < entity_kind_count && descriptors[id - 1].kind == k ? &descriptors[id - 1] : nullptr;
}

namespace {
void fall_out(RuleContext& ctx, const Entity& e) {
    const auto id = e.id;
    ctx.record(TraceKind::entity_removed, contracts::block_of(e.position), id.value,
               static_cast<std::uint64_t>(RemovalReason::fell_out_of_world));
    ctx.remove_entity(id);
}
} // namespace

void run_entity(RuleContext& ctx, EntityId id) {
    // Mutable lookup already touches the owning column.
    const auto* record = ctx.peek_entity(id);
    if (!record) return;
    if (!record->has_active_kind(ctx.bundle().rules->id)) throw std::invalid_argument("invalid or inactive entity kind");
    const auto now = ctx.now();
    if (record->last_tick == now) return; // At most one step per logical tick.
    if (animal_species(record->kind)) {
        if (record->has_cow_activity()) throw std::invalid_argument("cow activity is not active");
        if (record->returns) return;
        if (record->last_tick > now || !contracts::within_border(record->position) ||
            !valid_animal_height(*record, ctx.bundle(), ctx.world()) || entity_payload_fault(*record))
            throw std::invalid_argument("invalid stationary animal");
        entity_descriptor(record->kind)->tick(ctx, id, *ctx.entity(id));
        if (ctx.vehicle_of(id).value) detail::boats::follow(ctx, id);
        return;
    }
    auto* e = ctx.entity(id);
    if (!e) return;
    e->last_tick = now;
    // An entity more than 64 below the world is gone at the start of its
    // tick (items: torch_basics); falling blocks and primed TNT fall on
    // until their time is up (falling_void, tnt_void).
    if (e->kind != EntityKind::falling_block && e->kind != EntityKind::primed_tnt
        && e->position.y < static_cast<double>(ctx.world().min_y - 64)) {
        return fall_out(ctx, *e);
    }
    const auto kind = e->kind;
    entity_descriptor(kind)->tick(ctx, id, *e);
    if (ctx.vehicle_of(id).value) detail::boats::follow(ctx, id);
    // Entities that move every tick press plates and make buttons check
    // where their move ends (items, arrows and snowballs do in their tick).
    switch (kind) {
    case EntityKind::falling_block: case EntityKind::primed_tnt: case EntityKind::minecart: case EntityKind::boat:
        if (const auto* after = ctx.peek_entity(id)) detail::entity_inside(ctx, *after);
        break;
    default: break;
    }
}

physics::Aabb entity_bounds(const Entity& entity) {
    return detail::entity_box(entity);
}

} // namespace circuit::gameplay
