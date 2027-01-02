// SPDX-License-Identifier: AGPL-3.0-only
#include "ground_walk.hpp"
#include "footsteps.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include "entity_bearing.hpp"
#include "guardians.hpp"
#include "door_keeping.hpp"
#include "internal.hpp"
#include "marine.hpp"
#include "mount.hpp"
#include <circuit/gameplay/animal_motion.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;
void set_trip(Entity& e, std::optional<GroundRoam> route) {
    // A legal flight can extend beyond the saved goal range. Take the
    // step this turn and plan again next turn without keeping that goal.
    if (route && !GroundRoam{route->goal}.valid(0)) route.reset();
    if (!e.set_ground_roam(route)) throw std::logic_error("invalid ground trip");
}

bool sinks(EntityKind kind) noexcept {
    switch (kind) {
    case EntityKind::zombie: case EntityKind::husk: case EntityKind::zombie_villager: case EntityKind::zombified_piglin:
    case EntityKind::skeleton: case EntityKind::stray: case EntityKind::bogged: case EntityKind::wither_skeleton:
    case EntityKind::iron_golem: return true;
    default: return false;
    }
}

// How deep a creature goes down at once. One that has a victim risks more, by
// its health and the difficulty (nav_drops, husks of nine healths). None of 16
// that could have fallen fifteen did (probe creatures/ways).
int longest_drop(RuleContext& ctx, const Entity& e) {
    if (!e.undead_family() || !e.undead().activity.hunting()) return 3;
    const auto health = e.undead().health;
    const auto spare = static_cast<int>(health - e.maximum_health() * .33f) -
                       (3 - std::clamp<int>(ctx.difficulty(), 1, 3)) * 4;
    return std::min(14, 3 + std::max(0, spare));
}

AnimalMotionEffects thrust(RuleContext& ctx, const Entity& e, GroundWalker profile, float yaw, Vec3& speed, bool wet = false) {
    const float angle = yaw * (std::numbers::pi_v<float> / 180.f);
    // At .25 speed, the two releases add .06125 and .0625. At
    // .23 speed, this same release distinction gives the observed
    // post-friction magnitudes .028305737774353114 and .028883404402804506.
    const auto effects = AnimalMotionEffects::read(e.animal_effects(), 0,
                                                    e.contact.frost_modifier ? e.frozen_ticks : 0)
                             .leaping(e.attribute(contracts::AttributeKey::jump_strength, .42f));
    const auto attribute = effects.movement_speed(profile.speed + footsteps::speed_bonus(ctx, e));
    const float forward = std::min(1.f, ctx.bundle().protocol == 769 ? attribute * .98f : attribute);
    // After takeoff the incoming walk input is retained. The reduced
    // acceleration remains a float before multiplying in double.
    const double thrust = static_cast<double>(forward) * (e.on_ground && !wet ? attribute : .02f);
    speed.x -= thrust * table_sin(angle);
    speed.z += thrust * table_cos(angle);
    return effects;
}
} // namespace

namespace {
bool submerged(RuleContext& ctx, const Entity& e) {
    const auto at = contracts::block_of(e.position);
    return ctx.world().contains_y(at.y) && holds_water_fluid(ctx.block(at));
}

// Whether its feet are in lava, which slows it like water.
bool wades_lava(RuleContext& ctx, const Entity& e) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return false;
    const auto at = contracts::block_of(e.position);
    return ctx.world().contains_y(at.y) && is_lava(ctx.block(at));
}

bool shuns_fire(EntityKind kind) noexcept {
    return kind == EntityKind::cow || kind == EntityKind::pig || kind == EntityKind::chicken || kind == EntityKind::sheep ||
           kind == EntityKind::hoglin || kind == EntityKind::cat || mounts::mount(kind) ||
           (wild_kind(kind) && kind != EntityKind::bat && kind != EntityKind::wandering_trader);
}
} // namespace

float climbing_step(const Entity& e) noexcept {
    const auto* body = ground_mob_profile(e.kind);
    return static_cast<float>(e.attribute(contracts::AttributeKey::step_height,
                                          body ? body->step_height : e.kind == EntityKind::drowned ? 1.f : .6f));
}

bool ground_climber(const Entity& e) noexcept {
    if (animal_species(e.kind)) return e.animal().activity.walking() && !e.animal().injury.dead(e.kind);
    return e.undead_family() ? e.undead().health > 0 : ground_mob_profile(e.kind) && e.hostile_mob().health > 0;
}

bool swims_up(EntityKind kind) noexcept {
    return !sinks(kind) && !marine::swimmer(kind) && !guardians::aquatic(kind) && kind != EntityKind::drowned &&
           kind != EntityKind::enderman && kind != EntityKind::strider;
}

PathBody path_body(RuleContext& ctx, const Entity& e, GroundWalker walker) {
    PathBody b;
    b.wide = static_cast<std::uint8_t>(std::clamp(static_cast<int>(walker.width) + 1, 1, 4));
    b.tall = static_cast<std::uint8_t>(std::clamp(static_cast<int>(walker.height) + 1, 1, 5));
    b.step = climbing_step(e);
    b.drop = b.water_drop = static_cast<std::uint8_t>(longest_drop(ctx, e));
    b.floats = !sinks(e.kind);
    b.travel = std::clamp(walker.follow, 1., 128.);
    b.budget = static_cast<std::uint16_t>(std::clamp(b.travel * 16., 128., 768.));
    b.cost = usual_costs();
    b.near = usual_margins();
    const auto cost = [&](PathMatter m, std::int8_t in, std::int8_t beside) {
        b.cost[static_cast<std::size_t>(m)] = in;
        b.near[static_cast<std::size_t>(m)] = beside;
    };
    // The kinds that shun fire do not cross it even where there is no other way.
    if (shuns_fire(e.kind)) cost(PathMatter::fire, -1, 16);
    switch (e.kind) {
    case EntityKind::drowned:
        b.floats = false;
        cost(PathMatter::water, 0, ctx.bundle().protocol == 769 ? 8 : 0);
        b.careless = ctx.bundle().protocol == 772;
        break;
    case EntityKind::enderman: cost(PathMatter::water, -1, 8); break;
    case EntityKind::strider:
        cost(PathMatter::fire, 0, 0);
        cost(PathMatter::lava, 0, 0);
        cost(PathMatter::water, -1, 8);
        b.treads_lava = true;
        break;
    case EntityKind::wither_skeleton: cost(PathMatter::lava, 8, 0); break;
    case EntityKind::fox: cost(PathMatter::thorns, 0, 0); break;
    case EntityKind::goat: b.drop = 5; break; // but no deeper into water
    default: break;
    }
    // One that can break doors plans through them on every difficulty (nav_doors).
    b.opens_doors = door_keeping::keeps_doors(e.kind) || e.breaks_doors() || door_keeping::storms(ctx, e);
    // Most kinds plan over powder snow and sink into it; wolves do not.
    if (e.kind != EntityKind::wolf) b.treads_powder = true;
    return b;
}

namespace {
// The cell a creature stands in. On a shape that lifts it that is the one
// above, and at the edge of a block the supported one it is over most.
BlockPos standing(RuleContext& ctx, const PathBody& body, const Entity& e, double body_width) {
    auto from = path_anchor(e.position, body.wide);
    const auto lifted = [&](BlockPos p) {
        if (!ctx.world().contains_y(p.y)) return false;
        // Any of the cells below a wide body can lift it.
        for (int x = 0; x < body.wide; ++x) for (int z = 0; z < body.wide; ++z) {
            const auto c = path_cell(ctx.block({p.x + x, p.y, p.z + z}), ctx.bundle());
            if (c.top >= low_shape && c.inside != PathMatter::clear && p.y + c.top / 16. <= e.position.y + 1.e-3) return true;
        }
        return false;
    };
    if (body.treads_lava && ctx.world().contains_y(from.y) && is_lava(ctx.block(from))) ++from.y;
    else if (lifted(from)) ++from.y;
    if (!e.on_ground || foothold(ctx, body, from)) return from;
    // The cells of a wide body reach over the step beside it. It plans from
    // the top of that step (nav_steps slab_then_full_slab, turtles).
    if (body.wide > 1) {
        const BlockPos above{from.x, from.y + 1, from.z};
        return foothold(ctx, body, above) ? above : from;
    }
    auto best = from;
    double nearest = 4.;
    for (int x = -1; x <= 1; ++x) for (int z = -1; z <= 1; ++z) for (int y = 0; y <= 1; ++y) {
        const BlockPos p{from.x + x, from.y + y, from.z + z};
        const double dx = p.x + .5 - e.position.x, dz = p.z + .5 - e.position.z, reach = .5 + body_width * .5 - 1e-7;
        if (std::abs(dx) >= reach || std::abs(dz) >= reach || dx*dx + dz*dz >= nearest) continue;
        const auto floor = foothold(ctx, body, p);
        if (!floor || std::abs(*floor - e.position.y) > 1.e-3) continue;
        nearest = dx*dx + dz*dz;
        best = p;
    }
    return best;
}

// The cell from which a creature reaches a point: above what is there, or on
// the floor below it.
BlockPos landing(RuleContext& ctx, const PathBody& body, BlockPos goal) {
    if (!ctx.world().contains_y(goal.y)) return goal;
    if (body.treads_lava && is_lava(ctx.block(goal))) return {goal.x, goal.y + 1, goal.z};
    const auto c = path_cell(ctx.block(goal), ctx.bundle());
    if (c.inside == PathMatter::solid) return {goal.x, goal.y + 1, goal.z};
    auto one = body;
    one.wide = one.tall = 1;
    for (int y = 0; y <= 4; ++y)
        if (foothold(ctx, one, {goal.x, goal.y - y, goal.z})) return {goal.x, goal.y - y, goal.z};
    return goal;
}
} // namespace

bool can_approach(RuleContext& ctx, const Entity& e, BlockPos start, BlockPos goal, bool child) {
    const auto near = [&](BlockPos p) {
        const auto x = p.x-goal.x, y = p.y-goal.y, z = p.z-goal.z;
        return x*x + y*y + z*z <= 2;
    };
    if (near(start)) return true;
    const auto body = path_body(ctx, e, {child ? .3f : .6f, child ? .975f : 1.95f, 0.f, 48.});
    const auto way = find_way(ctx, body, start, goal);
    return !way.cells.empty() && near(way.cells.back());
}

namespace {
// One push toward the middle of a cell, with a jump where it is too high.
void step_to(RuleContext& ctx, Entity& e, GroundWalker profile, const PathBody& body, BlockPos step, double floor, bool wet, float& yaw, Vec3& speed) {
    const double dx = path_middle(step.x, body.wide) - e.position.x, dz = path_middle(step.z, body.wide) - e.position.z;
    constexpr double degrees = 180.f / std::numbers::pi_v<float>;
    const auto desired = static_cast<float>(entity_bearing(dx, dz) * degrees) - 90.f;
    auto delta = std::fmod(desired - yaw, 360.f);
    if (delta >= 180) delta -= 360;
    if (delta < -180) delta += 360;
    yaw = std::fmod(yaw + std::clamp(delta, -90.f, 90.f), 360.f);
    if (yaw < 0) yaw += 360;
    const auto effects = thrust(ctx, e, profile, yaw, speed, wet);
    // It jumps for a cell that is higher than it can climb. A creature that
    // climbs a whole block does not jump for the little more that a carpet on
    // a block needs, and stays below (nav_shapes_tall). From the bottom of
    // water it rises more slowly (nav_water).
    // A rabbit only moves by jumps, and takes the high one from farther off.
    if (e.on_ground && step.y - e.position.y > body.step && floor - e.position.y > body.step &&
        (dx * dx + dz * dz < 1. || e.kind == EntityKind::rabbit))
        speed.y = wet ? speed.y + .3 : std::max(e.kind == EntityKind::rabbit ? .45 : 0., static_cast<double>(effects.jump_velocity()));
}
} // namespace

bool steer_ground(RuleContext& ctx, Entity& e, GroundWalker profile, BlockPos goal,
                  std::uint8_t& heading, float& yaw, Vec3& speed, bool wall_pursuit) {
    const auto body = path_body(ctx, e, profile);
    const bool wet = submerged(ctx, e) || (!body.treads_lava && wades_lava(ctx, e));
    if (!e.on_ground && !wet && heading) {
        thrust(ctx, e, profile, yaw, speed);
        return true;
    }
    const auto from = standing(ctx, body, e, profile.width);
    BlockPos step = from;
    double floor = e.position.y;
    goal = landing(ctx, body, goal);
    // A wide body arrives when the first of its cells is the goal's (nav_water).
    if (goal == from) {
        heading = 0;
        // Counted to the cell of the goal, but still beside it.
        const auto at = path_anchor(e.position, body.wide);
        if (at.x == from.x && at.z == from.z) return false;
    } else {
        if (heading) {
            const auto code = heading - 1;
            if (const auto ahead = way_step(ctx, body, from, code % 3 - 1, code / 3 - 1)) step = *ahead;
            else heading = 0;
        }
        if (!heading) {
            const auto way = find_way(ctx, body, from, goal);
            if (way.cells.size() < 2) {
                if (!wall_pursuit || way.end == WayEnd::incomplete) return false;
                // A spider can press against a wall while its target is
                // above ground. This is a heading, never a teleport.
                step = goal;
            } else {
                step = way.cells[1];
                heading = static_cast<std::uint8_t>((step.z - from.z + 1) * 3 + step.x - from.x + 2);
            }
        }
        floor = foothold(ctx, body, step).value_or(step.y);
    }
    step_to(ctx, e, profile, body, step, floor, wet, yaw, speed);
    return true;
}

bool walk_cells(RuleContext& ctx, Entity& e, GroundWalker walker, BlockPos goal, std::optional<BlockPos>& next, bool beside,
                float& yaw, Vec3& speed) {
    const auto body = path_body(ctx, e, walker);
    const bool wet = submerged(ctx, e);
    const bool walking = next.has_value();
    if (!e.on_ground && !wet && (walking || e.tick_count > 1)) {
        if (walking) thrust(ctx, e, walker, yaw, speed);
        return walking;
    }
    // A way goes on to the next cell a little before the middle of one: from
    // .45 blocks for a zombie, from .6 for a baby (creatures/egg_hunt: .46 and
    // .73 are not there yet, .41 and .59 are), from .45 for a cow
    // (creatures/flights).
    const double near = walker.width > .75f ? walker.width / 2. : .75 - walker.width / 2.;
    const auto there = [&](BlockPos cell) {
        return std::abs(path_middle(cell.x, body.wide) - e.position.x) < near && std::abs(cell.y - e.position.y) < 1. &&
               std::abs(path_middle(cell.z, body.wide) - e.position.z) < near;
    };
    const auto ended = [&](BlockPos cell) {
        return beside && std::abs(cell.x - goal.x) + std::abs(cell.y - goal.y) + std::abs(cell.z - goal.z) <= 1;
    };
    auto step = walking ? *next : standing(ctx, body, e, walker.width);
    if (!walking || there(step)) {
        const auto way = ended(step) ? Way{} : find_way(ctx, body, step, goal);
        if (way.cells.size() > 1) step = way.cells[1];
        else if (ended(step) || there(step)) {
            next.reset();
            return false;
        }
    }
    step_to(ctx, e, walker, body, step, foothold(ctx, body, step).value_or(step.y), wet, yaw, speed);
    next = step;
    return true;
}

bool walk_middles(RuleContext& ctx, Entity& e, GroundWalker walker, BlockPos goal, float& yaw, Vec3& speed) {
    // The trip holds the cell it walks to.
    const auto trip = e.ground_roam();
    const auto before = trip && trip->heading ? std::optional(trip->goal) : std::nullopt;
    auto next = before;
    const bool on = walk_cells(ctx, e, walker, goal, next, false, yaw, speed);
    if (!next && (before || e.on_ground || submerged(ctx, e))) cancel_roam(e);
    else if (!next) return on;
    else if (e.on_ground || next != before || submerged(ctx, e)) set_trip(e, GroundRoam{*next, e.tick_count, 1});
    return on;
}

void pursue_ground(RuleContext& ctx, Entity& e, GroundWalker walker, BlockPos goal, float& yaw, Vec3& speed, bool wall_pursuit) {
    constexpr std::uint32_t pause = 20, longest = 100;
    auto trip = e.ground_roam();
    const auto now = e.tick_count;
    const auto moved = [&] {
        const double x = trip->goal.x - goal.x, y = trip->goal.y - goal.y, z = trip->goal.z - goal.z;
        return x*x + y*y + z*z >= 4.;
    };
    if (trip && now - trip->started >= longest) trip.reset();
    if (!trip || moved()) trip = GroundRoam{goal, now - pause, 0};
    if (!trip->heading && now - trip->started < pause) return;
    // What sinks falls to the bottom before it goes anywhere (nav_water).
    if (!trip->heading && !e.on_ground && (sinks(e.kind) || e.kind == EntityKind::drowned) && submerged(ctx, e)) {
        const auto body = path_body(ctx, e, walker);
        if (!foothold(ctx, body, path_anchor(e.position, body.wide))) return;
    }
    const auto before = trip->heading;
    const bool on = steer_ground(ctx, e, walker, goal, trip->heading, yaw, speed, wall_pursuit);
    if (!on) {
        // No way, or no nearer one: look again in a second.
        trip->heading = 0;
        trip->started = now;
    } else if (trip->heading != before) trip->started = now - pause;
    if (trip != e.ground_roam()) set_trip(e, trip);
}

namespace {
PathBody free_body(RuleContext& ctx, const Entity& e, GroundWalker walker, Medium medium) {
    auto body = path_body(ctx, e, walker);
    const auto water = static_cast<std::size_t>(PathMatter::water);
    body.dives = medium == Medium::water;
    body.flies = !body.dives;
    body.cost[water] = body.dives ? 0 : -1;
    body.near[water] = 0;
    return body;
}

int apart(BlockPos a, BlockPos b) noexcept {
    return std::max({std::abs(a.x - b.x), std::abs(a.y - b.y), std::abs(a.z - b.z)});
}

// A flier clears what lies on the floor of the cell.
std::optional<Vec3> stop_at(RuleContext& ctx, const PathBody& body, BlockPos p) {
    const auto floor = foothold(ctx, body, p);
    if (!floor) return {};
    return Vec3{path_middle(p.x, body.wide), body.flies ? *floor : p.y, path_middle(p.z, body.wide)};
}
} // namespace

std::optional<Vec3> next_stop(RuleContext& ctx, Entity& e, GroundWalker walker, Vec3 goal, Medium medium) {
    constexpr std::uint32_t pause = 20;
    const auto body = free_body(ctx, e, walker, medium);
    const auto from = path_anchor(e.position, body.wide), end = contracts::block_of(goal);
    if (from == end) {
        cancel_roam(e);
        return goal;
    }
    const auto direct = apart(from, end) <= 1 ? std::optional(goal) : std::nullopt;
    const auto now = e.tick_count;
    if (const auto trip = e.ground_roam(); trip && now - trip->started < pause) {
        if (!trip->heading) return direct;
        if (trip->goal != from && apart(trip->goal, from) <= 2) {
            if (auto stop = stop_at(ctx, body, trip->goal)) return stop;
        }
    }
    const auto way = find_way(ctx, body, from, end);
    if (way.cells.size() < 2) {
        set_trip(e, GroundRoam{from, now, 0});
        return direct;
    }
    const auto p = way.cells[1];
    const int code = (p.z - from.z + 1) * 3 + p.x - from.x + 2;
    set_trip(e, GroundRoam{p, now, static_cast<std::uint8_t>(code == 5 ? 1 : code)});
    return stop_at(ctx, body, p);
}

bool finishing(const Entity& e) {
    // Its rest of 6000 ticks has just begun. A cobweb makes the way longer
    // (nav_cost cobweb, rabbits and striders).
    const auto trip = e.ground_roam();
    const int longest = e.contact.drag == CreatureDrag::cobweb ? 600 : GroundRoam::limit;
    return trip && (wild_kind(e.kind) || e.kind == EntityKind::strider) && e.mob().equipped().profile.age > 6000 - longest &&
           e.tick_count - trip->started < GroundRoam::limit - 1;
}

std::optional<Vec3> last_leg(RuleContext& ctx, Entity& e, GroundWalker walker, Medium medium) {
    const auto trip = e.ground_roam();
    if (!trip) return {};
    const auto body = free_body(ctx, e, walker, medium);
    const auto from = path_anchor(e.position, body.wide);
    if (finishing(e) && trip->goal != from && apart(trip->goal, from) <= 8) {
        const auto way = find_way(ctx, body, from, trip->goal);
        if (way.cells.size() > 1) return stop_at(ctx, body, way.cells[1]);
    }
    cancel_roam(e);
    return {};
}

void finish_courtship(RuleContext& ctx, Entity& e, Vec3 mate) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !e.ground_hunter()) return;
    set_trip(e, GroundRoam{contracts::block_of(mate), e.tick_count, 0});
}

void glide(Vec3 from, Vec3 to, double level, double rise, float& yaw, Vec3& speed) {
    const double dx = to.x - from.x, dz = to.z - from.z;
    if (dx * dx + dz * dz > .01) {
        constexpr double degrees = 180.f / std::numbers::pi_v<float>;
        auto delta = std::fmod(static_cast<float>(entity_bearing(dx, dz) * degrees) - 90.f - yaw, 360.f);
        if (delta >= 180) delta -= 360;
        if (delta < -180) delta += 360;
        yaw = std::fmod(yaw + std::clamp(delta, -90.f, 90.f), 360.f);
        if (yaw < 0) yaw += 360;
        const float angle = yaw * (std::numbers::pi_v<float> / 180.f);
        speed.x -= level * table_sin(angle);
        speed.z += level * table_cos(angle);
    }
    // Recorded bees push fully up or down until they are at its height.
    speed.y += rise * std::clamp((to.y - from.y) * 16., -1., 1.);
}

namespace {
// Restrict searches to surfaces with clear headroom and live terrain.
// Prefer the nearest reachable source on the first accessible ring.
std::optional<BlockPos> shore(RuleContext& ctx, const Entity& e, BlockPos from, GroundWalker walker) {
    auto body = path_body(ctx, e, walker);
    body.travel = 16.;
    body.budget = 256;
    if (is_lava(ctx.block(from))) ++from.y;
    unsigned attempts = 0;
    for (int r = 1; r <= 8; ++r) {
        std::optional<BlockPos> best;
        int distance = 256;
        for (int x = -r; x <= r; ++x) for (int z = -r; z <= r; ++z) {
            if (std::max(std::abs(x), std::abs(z)) != r || x*x + z*z >= distance) continue;
            BlockPos p{from.x + x, from.y, from.z + z};
            if (!contracts::within_border(p) || !ctx.chunk_generation(contracts::chunk_of(p))) continue;
            for (int offset : {0, -1, 1, -2, -3}) {
                p.y = from.y + offset;
                if (!ctx.world().contains_y(p.y - 1) || !ctx.world().contains_y(p.y + 1) ||
                    !is_lava_source(ctx.block({p.x, p.y - 1, p.z})) || !foothold(ctx, body, p)) continue;
                const auto cost = x*x + z*z + offset*offset;
                if (cost >= distance) continue;
                distance = cost;
                best = p;
            }
        }
        if (best) {
            const auto way = find_way(ctx, body, from, *best);
            if (way.end == WayEnd::reached) return best;
            if (++attempts == 3) break;
        }
    }
    return {};
}
} // namespace

void cancel_roam(Entity& e) {
    if (const auto trip = e.ground_roam(); trip && !trip->at_door()) set_trip(e, {});
}

void advance_roam(Entity& e) {
    if (auto route = e.ground_roam(); route && route->heading && !route->at_door()) {
        route->heading = 0;
        set_trip(e, route);
    }
}

void roam_ground(RuleContext& ctx, Entity& e, GroundWalker walker, float& yaw, float& head_yaw, Vec3& speed) {
    auto route = e.ground_roam();
    if (route && e.tick_count - route->started >= GroundRoam::limit) {
        cancel_roam(e);
        return;
    }
    const bool ending = finishing(e);
    if (!e.on_ground && (!route || !route->heading) && !(ending && submerged(ctx, e))) return;
    if (ending && e.contact.drag == CreatureDrag::cobweb) route->started = e.tick_count;
    if (e.kind == EntityKind::strider) {
        const auto at = contracts::block_of(e.position);
        if (route && !e.mob().equipped().shivering && route->goal.y == at.y + 1 &&
            route->goal.x == at.x && route->goal.z == at.z) {
            cancel_roam(e);
            return;
        }
        if (!route && e.mob().equipped().shivering &&
            (e.tick_count + static_cast<std::uint32_t>(e.id.value)) % 40 == 20) {
            if (auto target = shore(ctx, e, at, walker)) route = GroundRoam{*target, e.tick_count};
        }
    }
    if (!route) {
        // Spread idle queries across actor ids. Sampling uses only this
        // actor's stream and never wakes a dormant column.
        if ((e.tick_count + static_cast<std::uint32_t>(e.id.value)) % 10) return;
        auto random = own_random(e);
        if (random.next_int(12)) {
            keep_random(e, random);
            return;
        }
        const auto from = contracts::block_of(e.position);
        auto goal = from;
        goal.x += static_cast<int>(random.next_int(21)) - 10;
        goal.z += static_cast<int>(random.next_int(21)) - 10;
        keep_random(e, random);
        if (goal == from || !contracts::within_border(goal) || !ctx.chunk_generation(contracts::chunk_of(goal))) return;
        route = GroundRoam{goal, e.tick_count};
    }
    if (!ctx.chunk_generation(contracts::chunk_of(route->goal)) ||
        !steer_ground(ctx, e, walker, route->goal, route->heading, yaw, speed)) {
        cancel_roam(e);
        return;
    }
    head_yaw = yaw;
    if (route != e.ground_roam()) set_trip(e, route);
}

} // namespace circuit::gameplay::detail
