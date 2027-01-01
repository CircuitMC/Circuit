// SPDX-License-Identifier: AGPL-3.0-only
#include "cow_navigation.hpp"
#include "cow_contact.hpp"
#include "entity_bearing.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/sky.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <set>
#include <utility>
#include <vector>

namespace circuit::gameplay::animal {
// The base movement speeds come from attribute queries on unmodified
// adults. Keep the rounded attribute for both acceleration factors.
float ground_speed(contracts::AnimalSpecies species) noexcept {
    using contracts::AnimalSpecies;
    switch (species) {
    case AnimalSpecies::cow: return 0.2F;
    case AnimalSpecies::sheep: return 0.23F;
    case AnimalSpecies::pig:
    case AnimalSpecies::chicken: return 0.25F;
    }
    return 0;
}

namespace {
using contracts::BlockPos;
using contracts::Vec3;
using contracts::AnimalSpecies;
// A nearby mate can be behind a wall with a much longer route around it.
// Bound the cost of each approach as well as its spatial search window.
// This is a Circuit limit. The exact server cutoff has not been measured.
constexpr std::uint8_t reach = 12;
constexpr std::uint8_t maximum_drop = 3;
constexpr GroundLimits limits(Dimensions body) { return {body, 1, maximum_drop, reach, 768, reach}; }

bool inside(const GroundView& terrain, Vec3 feet, bool falling = false) {
    return terrain.available && terrain.read && contracts::within_border(feet) &&
           terrain.world.min_y >= -4096 && terrain.world.height > 0 && terrain.world.height <= 8192 &&
           terrain.world.min_y <= 4096 && (terrain.world.contains_position_y(feet.y) ||
           (falling && feet.y >= terrain.world.min_y - 131072.0 &&
            feet.y < terrain.world.min_y + terrain.world.height + 4096.0));
}

bool valid(const GroundView& terrain, const Cow& cow) {
    return cow.uuid != entity::Uuid{} && inside(terrain, cow.position) &&
           contracts::valid_animal(cow.species, cow.timers.egg_lay_time.has_value()) &&
           !(cow.timers.age && cow.timers.in_love > 0);
}

// A jumping or falling actor may be above the walkable floor. Never probe
// deeper than the measured drop plus the step itself.
std::optional<BlockPos> floor_at(const GroundView& terrain, Vec3 at) {
    auto p = contracts::block_of(at);
    if (!terrain.available(contracts::chunk_of(p))) return {};
    for (int i = 0; i <= maximum_drop + 1 && terrain.world.contains_y(p.y - 1); ++i, --p.y) {
        const auto below = terrain.read({p.x, p.y - 1, p.z});
        if (below == GroundCell::solid) return p;
        if (below != GroundCell::open) break;
    }
    return {};
}

double trimmed(double v) { return std::abs(v) < 0.003 ? 0 : v; }

std::expected<Vec3, NavigationError>
displacement(const GroundView& terrain, Vec3 feet, Vec3 velocity, Dimensions size, bool falling = false) {
    const auto body = physics::box_at(feet, size.width, size.height);
    const auto area = body.expand_towards(velocity.x, velocity.y, velocity.z);
    std::vector<physics::Aabb> solids;
    for (int x = static_cast<int>(std::floor(area.min_x)); x < area.max_x; ++x) {
        for (int z = static_cast<int>(std::floor(area.min_z)); z < area.max_z; ++z) {
            for (int y = static_cast<int>(std::floor(area.min_y)); y < area.max_y; ++y) {
                const BlockPos p{x, y, z};
                if (!contracts::within_border(p) || !terrain.available(contracts::chunk_of(p)))
                    return std::unexpected(NavigationError::unavailable);
                // Only passive motion can leave the build interval. The
                // horizontal column must still be known beyond the terrain.
                if (falling && !terrain.world.contains_y(y)) continue;
                if (!terrain.world.contains_y(y)) return std::unexpected(NavigationError::unavailable);
                const auto cell = terrain.read(p);
                if (cell == GroundCell::unknown) return std::unexpected(NavigationError::unavailable);
                if (cell == GroundCell::open) continue;
                if (cell != GroundCell::solid) return std::unexpected(NavigationError::unsupported);
                const physics::Aabb cube{double(x), double(y), double(z), x + 1., y + 1., z + 1.};
                if (body.intersects(cube)) return std::unexpected(NavigationError::invalid);
                solids.push_back(cube);
            }
        }
    }
    return physics::collide_with(velocity, body, solids);
}

struct Choice {
    Pairing pairing{};
    CowHeading heading{};
    bool moving_target{};
};

std::expected<Choice, NavigationError>
choose(const GroundView& terrain, const Cow& self, std::span<const Cow> candidates,
       std::optional<Courtship> prior, CowTurn turn, bool preview) {
    if (!valid(terrain, self) || (prior && (prior->target == self.uuid || prior->target == entity::Uuid{})))
        return std::unexpected(NavigationError::invalid);
    if (!terrain.available(contracts::chunk_of(contracts::block_of(self.position))))
        return std::unexpected(NavigationError::unavailable);
    std::vector<Cow> nearby;
    std::set<entity::Uuid> seen;
    for (const auto& cow : candidates) {
        if (!valid(terrain, cow) || cow.species != self.species ||
            cow.uuid == self.uuid || !seen.insert(cow.uuid).second)
            return std::unexpected(NavigationError::invalid);
        const auto a = self.position, b = cow.position;
        if (cow.timers.in_love <= 0 || std::abs(a.x - b.x) > 8 || std::abs(a.z - b.z) > 8 ||
            std::abs(a.y - b.y) > 5 || !terrain.available(contracts::chunk_of(contracts::block_of(b))))
            continue;
        nearby.push_back(cow);
    }
    Choice result;
    if (preview && nearby.size() == 1 && nearby.front().position.y != self.position.y) {
        // A route to a different height can be inspected independently of
        // the level-ground pairing rule. Do not issue a birth in this case.
        if (self.timers.no_ai || self.timers.age ||
            (self.timers.in_love <= 0 && (!prior || prior->target != nearby.front().uuid)))
            return result;
        result.pairing = Courtship{nearby.front().uuid};
    } else {
        auto origin = self;
        if (nearby.size() == 1 && nearby.front().position.y != self.position.y) {
            const auto& other = nearby.front();
            const auto goal = floor_at(terrain, other.position);
            if (!other.timers.no_ai || !goal || goal->y != other.position.y)
                return std::unexpected(NavigationError::unsupported);
            // Only one stationary mate is in scope. Count a persistent
            // approach while climbing, but require equal heights to calve.
            origin.position.y = other.position.y;
            if (prior && prior->target == other.uuid) turn.evaluate = false;
        }
        const auto pairing = pair_herd(origin, nearby, prior, turn);
        if (!pairing) return std::unexpected(pairing.error() == PairingError::unsupported_group ?
                                              NavigationError::unsupported : NavigationError::invalid);
        result.pairing = *pairing;
    }
    if (const auto* current = std::get_if<Courtship>(&result.pairing))
        result.heading.target = current->target;
    else if (const auto* birth = std::get_if<Calving>(&result.pairing))
        result.heading.target = birth->target;
    else return result;
    const auto target = std::ranges::find(nearby, result.heading.target, &Cow::uuid);
    if (target == nearby.end()) return std::unexpected(NavigationError::invalid);
    result.moving_target = !target->timers.no_ai;
    const auto start = floor_at(terrain, self.position);
    const auto end = floor_at(terrain, target->position);
    if (!start || !end) return std::unexpected(NavigationError::unavailable);
    auto& route = result.heading.route;
    route = ground_path(terrain, limits(*dimensions(self.species, 0)), *start, *end);
    if (route.nodes.empty())
        return std::unexpected(route.end == PathEnd::incomplete ? NavigationError::unavailable : NavigationError::unsupported);
    return result;
}

bool valid_motion(const GroundView& terrain, const CowMotion& body, WalkingInput input, bool falling = false) {
    const auto v = body.velocity;
    // A boosted launch can retain more than one block of momentum
    // even after expiry. The entire swept volume still requires support.
    return inside(terrain, body.position, falling) && valid_velocity(v) && (falling || v.y >= -1) &&
           body.yaw >= 0 && body.yaw <= 360 && input >= WalkingInput::damped && input <= WalkingInput::direct &&
           (!body.waypoint || (contracts::within_border(*body.waypoint) && terrain.world.contains_y(body.waypoint->y)));
}

std::expected<CowMotion, NavigationError>
move_body(const GroundView& terrain, CowMotion body, Vec3 speed, AnimalSpecies species, bool falling = false) {
    const auto feet = body.position;
    const auto size = dimensions(species, 0);
    if (!size) return std::unexpected(NavigationError::invalid);
    const auto step = creature_displacement(std::exchange(body.contact, CreatureDrag::none), speed);
    const auto moved = displacement(terrain, feet, step, *size, falling);
    if (!moved) return std::unexpected(moved.error());
    const float drag = body.grounded ? 0.91F * 0.6F : 0.91F;
    body.position = {feet.x + moved->x, feet.y + moved->y, feet.z + moved->z};
    body.grounded = moved->y != step.y && step.y < 0;
    body.velocity = {moved->x == step.x ? speed.x * drag : 0.,
                     ((moved->y == step.y ? speed.y : 0.) - (body.no_gravity ? 0. : 0.08)) * 0.98F,
                     moved->z == step.z ? speed.z * drag : 0.};
    if (species == AnimalSpecies::chicken && !body.grounded && body.velocity.y < 0) body.velocity.y *= 0.6;
    return body;
}
} // namespace

// A moving adult may straddle the edge of two different floor heights.
// Walk only over observed dry landings within a normal descent. A spawn
// still requires full support across its entire footprint.
bool has_walking_floor(const GroundView& terrain, Vec3 position, AnimalSpecies species) {
    const auto size = dimensions(species, 0);
    if (!size) return false;
    if (!inside(terrain, position)) return false;
    const auto floor = floor_at(terrain, position);
    return floor && position.y - floor->y <= maximum_drop && displacement(terrain, position, {}, *size).has_value();
}

std::expected<CowMotion, NavigationError>
coast_cow(const GroundView& terrain, CowMotion body, AnimalSpecies species) {
    if (!valid_motion(terrain, body, WalkingInput::direct, true)) return std::unexpected(NavigationError::invalid);
    const auto v = body.velocity;
    body.waypoint.reset();
    auto moved = move_body(terrain, body, {trimmed(v.x), trimmed(v.y), trimmed(v.z)}, species, true);
    if (moved && !inside(terrain, moved->position, true)) return std::unexpected(NavigationError::unavailable);
    return moved;
}

std::expected<CowHeading, NavigationError>
courtship_route(const GroundView& terrain, const Cow& self, std::span<const Cow> candidates, entity::Uuid retained) {
    std::optional<Courtship> prior;
    if (retained != entity::Uuid{}) prior = Courtship{retained};
    auto choice = choose(terrain, self, candidates, prior, {true, false}, true);
    if (!choice) return std::unexpected(choice.error());
    return std::move(choice->heading);
}

std::expected<CowApproach, NavigationError>
plan_cow_approach(const GroundView& terrain, const Cow& self, std::span<const Cow> peers, CowMotion body,
                  std::optional<Courtship> prior, CowTurn turn, WalkingInput input) {
    if (!valid_motion(terrain, body, input) || self.position != body.position || (body.waypoint && !prior))
        return std::unexpected(NavigationError::invalid);
    auto choice = choose(terrain, self, peers, prior, turn, false);
    if (!choice) return std::unexpected(choice.error());
    const auto& direction = choice->heading;
    if (!prior || direction.target != prior->target) body.waypoint.reset();
    if (direction.target == entity::Uuid{}) return CowApproach{body, {}, {}};
    // Mobile partners can occupy a planned waypoint before this turn.
    // On a decision, stop pursuing the occupied cell. On intervening
    // turns only an existing leg continues. Momentum is independent.
    const auto occupied = direction.route.end == PathEnd::reached ? 2U : 1U;
    // An adult flock member also waits for its decision turn before
    // beginning a leg to a stationary target. Swapping east and west
    // did not change which actor took the first stride.
    const bool follow = choice->moving_target ?
        (turn.evaluate ? direction.route.nodes.size() > occupied : body.waypoint.has_value()) :
        (self.species == AnimalSpecies::cow || turn.evaluate || body.waypoint.has_value());
    auto next = walk_toward_cow(terrain, body, direction, input, follow, self.species);
    if (!next) return std::unexpected(next.error());
    CowApproach result{*next, choice->pairing, direction.route.end};
    if (const auto* birth = std::get_if<Calving>(&result.pairing)) {
        const auto pushed = birth_contact(birth->position, result.motion.position, result.motion.velocity, self.species);
        if (!pushed) return std::unexpected(NavigationError::unsupported);
        result.motion.waypoint.reset();
        result.motion.velocity = pushed->parent;
        result.calf_velocity = pushed->calf;
    }
    return result;
}

enum class WalkGoal { mate, food };

static std::expected<CowMotion, NavigationError>
walk_route(const GroundView& terrain, CowMotion body, const GroundPath& path, WalkingInput input,
           bool follow, AnimalSpecies species, float speed_attribute, WalkGoal goal) {
    const auto size = dimensions(species, 0);
    if (!size) return std::unexpected(NavigationError::invalid);
    const auto walking = limits(*size);
    const auto feet = body.position;
    const auto v = body.velocity;
    if (!valid_motion(terrain, body, input) || path.nodes.empty() ||
        path.end < PathEnd::reached || path.end >= PathEnd::invalid)
        return std::unexpected(NavigationError::invalid);
    const auto start = floor_at(terrain, feet);
    if (!start || *start != path.nodes.front()) return std::unexpected(NavigationError::unavailable);
    // The target occupies the last cell. A blocked route can still
    // approach the last reachable cell without crossing the barrier.
    const auto last = path.nodes.size() - 1;
    const auto stop = goal == WalkGoal::mate && last && path.end == PathEnd::reached ? last - 1 : last;
    // Before the trailing edge releases the high floor, the stored
    // horizontal waypoint can already refer to the landing cell. Use
    // its loaded floor for arrival. Once airborne the route is fresh.
    if (body.grounded && body.waypoint && body.waypoint->x == start->x &&
        body.waypoint->z == start->z && start->y < feet.y && feet.y - start->y <= walking.drop)
        body.waypoint = *start;
    const auto arrived = [&](BlockPos pos) {
        // During descent advance past the drop cell as soon as the body
        // is falling over it, even when the landing is still far below.
        const bool dropping = !body.grounded && v.y < 0 && pos.y < feet.y;
        // Measured horizontal arrival on the two flat pen axes. Chickens
        // change cells even when their narrower body clears the waypoint.
        const auto offset = std::max(std::abs(pos.x + 0.5 - feet.x), std::abs(pos.z + 0.5 - feet.z));
        const bool near = species == AnimalSpecies::chicken ? offset <= 0.5 :
                          species == AnimalSpecies::sheep ? offset < size->width / 2 : offset <= size->width / 2;
        return near &&
               (dropping || std::abs(pos.y - feet.y) < 1);
    };
    const auto adjacent = [&](BlockPos p) {
        return std::max(std::abs(double(p.x) - start->x), std::abs(double(p.z) - start->z)) <= 1 &&
               double(p.y) - start->y <= walking.climb && double(start->y) - p.y <= walking.drop;
    };
    auto waypoint = path.nodes[stop ? 1 : 0];
    if (!adjacent(waypoint)) return std::unexpected(NavigationError::invalid);
    if (body.waypoint && !arrived(*body.waypoint) && adjacent(*body.waypoint) && *body.waypoint != waypoint) {
        auto check = walking;
        check.radius = 1;
        check.budget = 2;
        if (ground_path(terrain, check, *start, *body.waypoint).end == PathEnd::reached)
            waypoint = *body.waypoint;
    }
    const auto dx = waypoint.x + 0.5 - feet.x, dz = waypoint.z + 0.5 - feet.z;
    const double distance = std::sqrt(dx * dx + dz * dz);
    const bool steer = follow && !arrived(waypoint) && (body.grounded || v.x || v.z || v.y > 0);
    // A food follower keeps its launch bearing over the riser and
    // through the first step that reacquires a ground waypoint. A
    // descent continues steering toward each new cell.
    const bool climbing = goal == WalkGoal::food && waypoint.y > start->y;
    const bool landing = feet.y == waypoint.y && !body.waypoint;
    if (steer && (!climbing || body.grounded)) body.waypoint = waypoint;
    else body.waypoint.reset();
    Vec3 speed{trimmed(v.x), trimmed(v.y), trimmed(v.z)};
    if (steer) {
        const auto forward = std::min(1.F, input == WalkingInput::damped ? speed_attribute * 0.98F : speed_attribute);
        const double accel = static_cast<double>(forward) * (body.grounded ? speed_attribute : 0.02F);
        // Quantize the facing before table lookup. Approaching along
        // negative X can leave a small but measurable Z component.
        if (!climbing || (body.grounded && !landing)) {
            constexpr double degrees = 180.0F / std::numbers::pi_v<float>;
            const auto desired = static_cast<float>(detail::entity_bearing(dx, dz) * degrees) - 90.0F;
            auto turn = std::fmod(desired - body.yaw, 360.0F);
            if (turn >= 180) turn -= 360;
            if (turn < -180) turn += 360;
            body.yaw += std::clamp(turn, -90.0F, 90.0F);
            if (body.yaw < 0) body.yaw += 360;
            if (body.yaw > 360) body.yaw -= 360;
        }
        const float angle = body.yaw * (std::numbers::pi_v<float> / 180.0F);
        speed.x -= accel * table_sin(angle);
        speed.z += accel * table_cos(angle);
        if (body.grounded && waypoint.y > feet.y && distance < 1) speed.y = body.effects.jump_velocity();
    }
    return move_body(terrain, body, speed, species);
}

std::expected<CowMotion, NavigationError>
walk_toward_cow(const GroundView& terrain, CowMotion body, const CowHeading& heading, WalkingInput input, bool follow,
                AnimalSpecies species) {
    if (heading.target == entity::Uuid{}) return std::unexpected(NavigationError::invalid);
    const auto speed = body.effects.movement_speed(body.speed.value_or(ground_speed(species)));
    return walk_route(terrain, body, heading.route, input, follow, species, speed, WalkGoal::mate);
}

std::expected<CowMotion, NavigationError>
follow_food(const GroundView& terrain, CowMotion body, Vec3 target, WalkingInput input, AnimalSpecies species) {
    const auto feet = body.position;
    const auto step = food_step_height(species);
    if (!valid_motion(terrain, body, input) || !inside(terrain, target) ||
        target.y != std::floor(target.y) || std::abs(target.y - feet.y) > step)
        return std::unexpected(NavigationError::invalid);
    const auto size = dimensions(species, 0);
    if (!size) return std::unexpected(NavigationError::invalid);
    const auto start = floor_at(terrain, feet);
    if (!start || std::abs(target.y - start->y) > step)
        return std::unexpected(NavigationError::unavailable);
    // Permit only the change of level needed to reach the player.
    // A hole in an otherwise flat route is still a barrier.
    auto bound = limits(*size);
    bound.climb = target.y > start->y;
    bound.drop = target.y < start->y;
    const auto path = ground_path(terrain, bound, *start, contracts::block_of(target));
    if (path.end != PathEnd::reached) return std::unexpected(NavigationError::unavailable);
    // Alternating speed and slowness on an established pursuit
    // distinguishes the following factors even for sheep and pigs.
    double factor = 1.;
    switch (species) {
    case AnimalSpecies::pig: factor = 1.2; break;
    case AnimalSpecies::sheep: factor = 1.1; break;
    case AnimalSpecies::cow: factor = 1.25; break;
    case AnimalSpecies::chicken: break;
    }
    const auto speed = body.effects.movement_speed(body.speed.value_or(ground_speed(species)), factor);
    return walk_route(terrain, body, path, input, true, species, speed, WalkGoal::food);
}
} // namespace circuit::gameplay::animal
