// SPDX-License-Identifier: AGPL-3.0-only
#include "cow_navigation.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <utility>

namespace circuit::gameplay::animal {
namespace {
using contracts::BlockPos;
using contracts::Vec3;
constexpr auto size = *dimensions(contracts::AnimalSpecies::cow, 0);
constexpr GroundLimits walking{size, 1, 3, 12, 768};

bool inside(const GroundView& terrain, Vec3 feet) {
    return terrain.available && terrain.read && contracts::within_border(feet) &&
           terrain.world.min_y >= -4096 && terrain.world.height > 0 && terrain.world.height <= 8192 &&
           terrain.world.min_y <= 4096 && terrain.world.contains_position_y(feet.y);
}

bool valid(const GroundView& terrain, const Cow& cow) {
    return cow.uuid != entity::Uuid{} && inside(terrain, cow.position) && !cow.timers.egg_lay_time &&
           !(cow.timers.age && cow.timers.in_love > 0);
}

// A jumping or falling actor may be above the walkable floor. Never probe
// deeper than the measured drop plus the step itself.
std::optional<BlockPos> floor_at(const GroundView& terrain, Vec3 at) {
    auto p = contracts::block_of(at);
    if (!terrain.available(contracts::chunk_of(p))) return {};
    for (int i = 0; i <= walking.drop + 1 && terrain.world.contains_y(p.y - 1); ++i, --p.y) {
        const auto below = terrain.read({p.x, p.y - 1, p.z});
        if (below == GroundCell::solid) return p;
        if (below != GroundCell::open) break;
    }
    return {};
}

double trimmed(double v) { return std::abs(v) < 0.003 ? 0 : v; }

std::expected<Vec3, NavigationError> displacement(const GroundView& terrain, Vec3 feet, Vec3 velocity) {
    const auto body = physics::box_at(feet, size.width, size.height);
    const auto area = body.expand_towards(velocity.x, velocity.y, velocity.z);
    std::vector<physics::Aabb> solids;
    for (int x = static_cast<int>(std::floor(area.min_x)); x < area.max_x; ++x) {
        for (int z = static_cast<int>(std::floor(area.min_z)); z < area.max_z; ++z) {
            for (int y = static_cast<int>(std::floor(area.min_y)); y < area.max_y; ++y) {
                const BlockPos p{x, y, z};
                if (!contracts::within_border(p) || !terrain.world.contains_y(y) || !terrain.available(contracts::chunk_of(p)))
                    return std::unexpected(NavigationError::unavailable);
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
} // namespace

std::expected<CowHeading, NavigationError>
courtship_route(const GroundView& terrain, const Cow& self, std::span<const Cow> candidates, entity::Uuid retained) {
    if (!valid(terrain, self) || retained == self.uuid) return std::unexpected(NavigationError::invalid);
    if (candidates.size() > 2) return std::unexpected(NavigationError::unsupported);
    if (self.timers.no_ai || self.timers.age) return CowHeading{};
    auto start = floor_at(terrain, self.position);
    if (!start) return std::unexpected(NavigationError::unavailable);
    std::array<Cow, 2> nearby{};
    std::size_t count{};
    if (candidates.size() == 2 && candidates.front().uuid == candidates.back().uuid)
        return std::unexpected(NavigationError::invalid);
    for (const auto& cow : candidates) {
        if (!valid(terrain, cow) || cow.uuid == self.uuid)
            return std::unexpected(NavigationError::invalid);
        if (cow.timers.in_love <= 0 || !terrain.available(contracts::chunk_of(contracts::block_of(cow.position)))) continue;
        const auto a = self.position, b = cow.position;
        if (std::abs(a.x - b.x) > 8 || std::abs(a.z - b.z) > 8 || std::abs(a.y - b.y) > 5) continue;
        nearby[count++] = cow;
    }
    if (!count) return CowHeading{};
    const Cow* target{};
    if (count == 1) {
        if (self.timers.in_love <= 0 && retained != nearby[0].uuid) return CowHeading{};
        target = &nearby[0];
    } else {
        // The paired selection rule owns encounter-order ties. This query
        // cannot advance its actual elapsed counter or issue a birth.
        std::optional<Courtship> existing;
        if (retained != entity::Uuid{}) existing = Courtship{retained, 0};
        const auto choice = pair_cow(self, nearby, existing, {true, false});
        if (!choice) return std::unexpected(NavigationError::unsupported);
        const auto* goal = std::get_if<Courtship>(&*choice);
        if (!goal) return CowHeading{};
        target = &nearby[nearby[0].uuid == goal->target ? 0 : 1];
    }
    const auto end = floor_at(terrain, target->position);
    if (!end) return std::unexpected(NavigationError::unavailable);
    auto route = ground_path(terrain, walking, *start, *end);
    if (route.nodes.empty())
        return std::unexpected(route.end == PathEnd::incomplete ? NavigationError::unavailable : NavigationError::unsupported);
    return CowHeading{target->uuid, std::move(route)};
}

std::expected<CowMotion, NavigationError>
walk_toward_cow(const GroundView& terrain, CowMotion body, const CowHeading& heading, WalkingInput input) {
    const auto& path = heading.route;
    const auto feet = body.position;
    const auto v = body.velocity;
    if (!inside(terrain, feet) || !contracts::finite(v) || std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}) > 1 ||
        !(body.yaw >= 0 && body.yaw <= 360) ||
        input < WalkingInput::damped || input > WalkingInput::direct || heading.target == entity::Uuid{} ||
        path.nodes.empty() || path.end < PathEnd::reached || path.end >= PathEnd::invalid ||
        (body.waypoint && (!contracts::within_border(*body.waypoint) || !terrain.world.contains_y(body.waypoint->y))))
        return std::unexpected(NavigationError::invalid);
    const auto start = floor_at(terrain, feet);
    if (!start || *start != path.nodes.front()) return std::unexpected(NavigationError::unavailable);
    // The target occupies the last cell. A blocked route can still
    // approach the last reachable cell without crossing the barrier.
    const auto last = path.nodes.size() - 1;
    const auto stop = last && path.end == PathEnd::reached ? last - 1 : last;
    const auto arrived = [&](BlockPos pos) {
        // During descent advance past the drop cell as soon as the body
        // is falling over it, even when the landing is still far below.
        const bool dropping = !body.grounded && v.y < 0 && pos.y < feet.y;
        return std::abs(pos.x + 0.5 - feet.x) <= size.width / 2 &&
               std::abs(pos.z + 0.5 - feet.z) <= size.width / 2 &&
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
    const bool steer = !arrived(waypoint) && (body.grounded || v.x || v.z || v.y > 0);
    if (steer) body.waypoint = waypoint;
    else body.waypoint.reset();
    Vec3 speed{trimmed(v.x), trimmed(v.y), trimmed(v.z)};
    if (steer) {
        // The measured speed attribute is 0.2f. Rounding the input
        // before applying acceleration matters for the damped profile.
        constexpr float speed_attribute = 0.2F;
        const float forward = input == WalkingInput::damped ? speed_attribute * 0.98F : speed_attribute;
        const double accel = static_cast<double>(forward) * (body.grounded ? speed_attribute : 0.02F);
        // Quantize the facing before table lookup. Approaching along
        // negative X can leave a small but measurable Z component.
        constexpr double degrees = 180.0F / std::numbers::pi_v<float>;
        const auto desired = static_cast<float>(std::atan2(dz, dx) * degrees) - 90.0F;
        auto turn = std::fmod(desired - body.yaw, 360.0F);
        if (turn >= 180) turn -= 360;
        if (turn < -180) turn += 360;
        body.yaw += std::clamp(turn, -90.0F, 90.0F);
        if (body.yaw < 0) body.yaw += 360;
        if (body.yaw > 360) body.yaw -= 360;
        const float angle = body.yaw * (std::numbers::pi_v<float> / 180.0F);
        speed.x -= accel * table_sin(angle);
        speed.z += accel * table_cos(angle);
        if (body.grounded && waypoint.y > feet.y && distance < 1) speed.y = 0.42F;
    }
    const auto moved = displacement(terrain, feet, speed);
    if (!moved) return std::unexpected(moved.error());
    const float drag = body.grounded ? 0.91F * 0.6F : 0.91F;
    body.position = {feet.x + moved->x, feet.y + moved->y, feet.z + moved->z};
    body.grounded = moved->y != speed.y && speed.y < 0;
    body.velocity = {moved->x == speed.x ? speed.x * drag : 0.,
                     ((moved->y == speed.y ? speed.y : 0.) - 0.08) * 0.98F,
                     moved->z == speed.z ? speed.z * drag : 0.};
    return body;
}
} // namespace circuit::gameplay::animal
