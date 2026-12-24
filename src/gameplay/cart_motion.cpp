// SPDX-License-Identifier: AGPL-3.0-only
#include "cart_motion.hpp"
#include "circuit/gameplay/sky.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::cart {
namespace {
using contracts::Vec3;
using blocks::RailKind;
using End = std::array<int, 3>;
constexpr double lip = 1.e-5f;
constexpr double diagonal = std::numbers::sqrt2_v<float>;

double length(Vec3 d) { return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z); }
double speed(Vec3 v) { return std::sqrt(v.x * v.x + v.z * v.z); }
Vec3 scale(Vec3 d, double x) { return {d.x * x, d.y * x, d.z * x}; }
Vec3 delta(Vec3 p, Vec3 start) { return {p.x - start.x, p.y - start.y, p.z - start.z}; }
bool rising(RailShape r) { return r >= RailShape::ascending_east && r <= RailShape::ascending_south; }

std::optional<BlockPos> rail_at(RuleContext& ctx, Vec3 p) {
    const auto cell = contracts::block_of(p);
    const auto below = cell.relative(Direction::down);
    const auto low = ctx.block(below);
    if (low.is(BlockType::rail) && rising(static_cast<RailShape>(low.level())) && p.y <= cell.y + .10001)
        return below;
    if (ctx.block(cell).is(BlockType::rail)) return cell;
    return {};
}

End forward(Exits pair, Vec3 v) {
    return v.x * (pair.b[0] - pair.a[0]) + v.z * (pair.b[2] - pair.a[2]) > 0. ? pair.b : pair.a;
}

struct Segment {
    BlockPos cell;
    RailShape shape;
    Exits pair;

    Segment(BlockPos at, BlockState rail) : cell(at), shape(static_cast<RailShape>(rail.level())), pair(exits(shape)) {}

    Vec3 end(End out) const {
        return {cell.x + .5 + out[0] * (.5 + lip), cell.y + .1 + (rising(shape) && !out[1] ? 1 : 0),
                cell.z + .5 + out[2] * (.5 + lip)};
    }

    End high() const { return pair.a[1] ? pair.b : pair.a; }
    BlockPos support() const { return {cell.x + high()[0], cell.y, cell.z + high()[2]}; }

    Vec3 nearest(Vec3 p, End out) const {
        const double a = cell.x + .5 + pair.a[0] * .5, b = cell.z + .5 + pair.a[2] * .5;
        const double dx = (pair.b[0] - pair.a[0]) * .5, dz = (pair.b[2] - pair.a[2]) * .5;
        const double t = ((p.x - a) * dx + (p.z - b) * dz) / (dx * dx + dz * dz);
        const double h = rising(shape) ? (out == pair.a ? 1. - t : t) : 0.;
        return {a + dx * t, cell.y + .1 + h, b + dz * t};
    }
};

float degrees(double y, double x) {
    return static_cast<float>(std::atan2(y, x) * 180. / std::numbers::pi);
}

void face(MinecartPayload& car, Vec3 motion, bool snap = false) {
    const auto run = speed(motion);
    if (run < 1.e-7) {
        if (!motion.y) car.pitch = 0.f;
        return;
    }
    auto yaw = degrees(motion.z, -motion.x);
    if (car.flipped) yaw += 180.f;
    const auto turn = std::remainder(yaw - car.yaw, 360.f);
    if (std::abs(turn) >= 170.f) {
        yaw += 180.f;
        car.flipped = !car.flipped;
    }
    car.yaw = std::fmod(yaw + 360.f, 360.f);
    const float tilt = std::clamp(degrees(motion.y, run), -45.f, 45.f);
    car.pitch = tilt == 0.f ? 0.f : car.flipped && !snap ? -tilt : tilt;
}

void snap(const Segment& rail, MinecartPayload& car, Vec3& p, Vec3 v) {
    const auto out = forward(rail.pair, v);
    const auto other = out == rail.pair.a ? rail.pair.b : rail.pair.a;
    p = rail.nearest(p, out);
    Vec3 tangent{(out[0] - other[0]) * .5, double(out[1] - other[1]), (out[2] - other[2]) * .5};
    if (tangent.x && tangent.z && std::abs(std::remainder(degrees(tangent.z, -tangent.x) - car.yaw, 360.f)) > 90.f)
        tangent = scale(tangent, -1.);
    face(car, tangent, true);
}

void sample(std::vector<CartStep>& path, const MinecartPayload& car, Vec3 p, Vec3 v, double weight) {
    path.push_back({p, v, car.yaw, car.pitch, static_cast<float>(weight)});
}

double limit(RuleContext& ctx, const Entity& e) {
    const auto value = ctx.game_rule("minecartMaxSpeed") / 20.;
    return value * (e.minecart().in_water ? .5 : 1.) * (e.minecart().load.type() == CartType::furnace ? .5 : 1.);
}

Vec3 traction(const Entity& e, Vec3 v, contracts::FurnaceCart* motor, double cap) {
    const bool wet = e.minecart().in_water;
    v.y = 0.;
    if (motor) {
        const double force = length({motor->push_x, motor->push_y, motor->push_z});
        if (force * force > 1.e-7) {
            if (speed(v) * speed(v) > .001) {
                const auto dot = motor->push_x * v.x + motor->push_z * v.z;
                const auto h = speed(v);
                const auto push = scale({v.x / h, 0., v.z / h}, dot == 0. ? 0. : std::copysign(force, dot));
                motor->push_x = push.x;
                motor->push_y = 0.;
                motor->push_z = push.z;
            }
            v = {.8 * v.x + motor->push_x, 0., .8 * v.z + motor->push_z};
            if (wet) v = scale(v, .1);
        } else v = scale(v, .98);
    }
    if (inventory(e)) {
        const auto& load = *e.minecart().load;
        float drag = .98f;
        if (!load.loot) drag += (15 - fullness(load)) * .001f;
        if (wet) drag *= .95f;
        v = scale(v, drag);
    } else {
        v = scale(v, e.minecart().ride.read().seats[0].occupied() ? .997 : .975);
        if (wet) v = scale(v, .95f);
    }
    const double h = speed(v);
    return h > cap ? scale({v.x / h, v.y / h, v.z / h}, cap) : v;
}

struct Dynamics {
    double cap;
    bool first{true}, slope{}, braked{}, boosted{};

    void pass(RuleContext& ctx, Entity& e, const Segment& rail, BlockState s, Vec3& v,
              contracts::FurnaceCart* motor, bool& activated) {
        const auto kind = static_cast<RailKind>(s.variant());
        if (kind == RailKind::activator) {
            activated |= s.flag();
            if (const auto& load = e.minecart().load; load.type() == CartType::hopper && s.flag() != load->disabled) {
                auto updated = *load;
                updated.disabled = s.flag();
                e.minecart().load = CartRecord(std::move(updated));
            }
        } else if (kind == RailKind::detector && !s.flag()) detector_crossed(ctx, rail.cell);
        if (!slope && rising(rail.shape)) {
            slope = true;
            const auto gradient = std::max(.0078125, .02 * speed(v)) * (e.minecart().in_water ? .2 : 1.);
            v.x -= rail.high()[0] * gradient;
            v.z -= rail.high()[2] * gradient;
        }
        if (first && rider_input(ctx, e, v)) braked = true;
        if (kind == RailKind::powered && !s.flag() && !braked) {
            braked = true;
            v = speed(v) < .03 ? Vec3{} : scale(v, .5);
        }
        if (first) {
            first = false;
            v = traction(e, v, motor, cap);
        }
        if (kind == RailKind::powered && s.flag() && !boosted) {
            boosted = true;
            const double h = speed(v);
            if (h > .01) v = scale({v.x / h, v.y / h, v.z / h}, h + .06);
            else if (rail.shape == RailShape::east_west) {
                if (is_conductor(ctx.block(rail.cell.relative(Direction::west)))) v.x = .2;
                else if (is_conductor(ctx.block(rail.cell.relative(Direction::east)))) v.x = -.2;
            } else if (rail.shape == RailShape::north_south) {
                if (is_conductor(ctx.block(rail.cell.relative(Direction::north)))) v.z = .2;
                else if (is_conductor(ctx.block(rail.cell.relative(Direction::south)))) v.z = -.2;
            }
        }
    }
};

void airborne(RuleContext& ctx, Entity& e, Vec3& p, Vec3& v, double cap, bool& collided) {
    v.x = std::clamp(v.x, -cap, cap);
    v.z = std::clamp(v.z, -cap, cap);
    if (e.on_ground) v = scale(v, .5);
    const auto step = v;
    Vec3 moved{};
    e.on_ground = move_entity(ctx, p, v, double(.98f), double(.7f), &e, &moved);
    collided |= std::abs(moved.x - step.x) > lip || std::abs(moved.z - step.z) > lip;
    entity_fell(ctx, e, p, moved, e.on_ground);
    v = touch(ctx, e, p, v);
    if (!e.on_ground) v = scale(v, .95);
    else if (std::abs(v.y) < .1) {
        const auto below = ground_cell(ctx, physics::box_at(p, double(.98f), double(.7f)), p, moved, true, .2);
        if (ctx.world().contains_y(below.y) && ctx.block(below).is(BlockType::slime_block)) {
            const double keep = .4 + std::abs(v.y) * .2;
            v.x *= keep;
            v.z *= keep;
        }
    }
    face(e.minecart(), moved);
}
} // namespace

bool rider_input(RuleContext& ctx, const Entity& e, Vec3& v) {
    const auto bits = e.minecart().input;
    if (!bits || speed(v) >= .1) return false;
    const auto rider = e.vehicle_ride().read().seats[0].player;
    const auto* player = ctx.peek_player(rider);
    if (!player || !player->avatar || player->avatar->vehicle != e.id) return false;
    const auto forward = int(bits & 1) - int((bits >> 1) & 1);
    const auto left = int((bits >> 2) & 1) - int((bits >> 3) & 1);
    if (!forward && !left) return false;
    const auto angle = player->avatar->yaw * (std::numbers::pi_v<float> / 180.f);
    const auto dx = left * table_cos(angle) - forward * table_sin(angle);
    const auto dz = left * table_sin(angle) + forward * table_cos(angle);
    const auto unit = .001 / std::sqrt(double(dx) * dx + double(dz) * dz);
    v.x += dx * unit;
    v.z += dz * unit;
    return true;
}

void align(RuleContext& ctx, Entity& e) {
    if (auto cell = rail_at(ctx, e.position))
        snap(Segment(*cell, ctx.block(*cell)), e.minecart(), e.position, e.velocity);
}

void roll(RuleContext& ctx, Entity& e, Vec3& p, Vec3& v, contracts::FurnaceCart* motor,
          bool& activated, bool& collided) {
    Dynamics forces{limit(ctx, e)};
    auto& car = e.minecart();
    std::vector<CartStep> path;
    double left = speed(v);
    // Charge drag, slope, boost and braking at most once each, even
    // when this tick traverses several rails of the same kind.
    do {
        const auto cell = rail_at(ctx, p);
        if (!cell) {
            const auto from = p;
            airborne(ctx, e, p, v, forces.cap, collided);
            const auto distance = length(delta(p, from));
            if (distance > 0. || v != e.velocity)
                sample(path, car, p, v, distance > 0. ? std::min(distance, forces.cap) : 1.);
            break;
        }
        const auto state = ctx.block(*cell);
        const Segment track(*cell, state);
        const bool incline = rising(track.shape);
        if (forces.first && (e.tick_count == 1 || (!incline && std::abs(p.y - cell->y - .1) > lip))) {
            const auto old = p;
            snap(track, car, p, v);
            const auto d = length(delta(p, old));
            if (d > 1.e-7) sample(path, car, p, v, d);
        }
        e.fall_distance = 0.;
        e.on_ground = false;
        const auto previous = speed(v);
        const bool opening = forces.first;
        forces.pass(ctx, e, track, state, v, motor, activated);
        const double current = speed(v);
        left = opening ? current : left + (current - previous);
        if (current < 1.e-5) v = {};
        if (!speed(v) || left < 1.e-5) {
            if (previous != speed(v) || (e.velocity != v && path.empty())) sample(path, car, p, v, 1.);
            break;
        }

        // Cross each edge slightly into the next cell. A curve consumes
        // its chord length. A full slope consumes one horizontal block.
        const auto out = forward(track.pair, v);
        const auto target = track.end(out);
        const auto d = delta(target, p);
        const auto distance = length(d);
        const auto run = speed(d);
        if (run < 1.e-7) break;
        // The direction first, then the speed over the length that direction
        // came out with, and the step along it (exact in 157 of 157 steps on
        // slopes, 247 in curves and 4750 on level track, the speed in all but 9;
        // steps into another cell to the last bit).
        const Vec3 toward{d.x / distance, d.y / distance, d.z / distance};
        v = scale(toward, current / speed(toward));
        // Straight down onto the low end of a slope nearly all of it is height.
        v.y = std::clamp(v.y, -max_entity_speed, max_entity_speed);
        const double factor = incline ? diagonal : 1.;
        const auto move = distance <= left * factor ? d : scale(toward, left * factor);
        Vec3 moved{};
        if (incline) {
            slope_step(ctx, e, track.support(), p, move, moved);
            // It can come to stand on another cart below it (cart_trains).
            e.on_ground = move.y < 0. && std::abs(moved.y - move.y) > lip;
        } else {
            auto unused = v;
            move_entity(ctx, p, unused, move, double(.98f), double(.7f), &e, &moved);
        }
        // On rails only the other carts feel it: this one goes on with the
        // speed of its step, or stands when it could not move at all.
        const auto stopped = [](double done, double wanted, double speed) { return std::abs(done - wanted) > lip ? 0. : speed; };
        (void)touch(ctx, e, p, {stopped(moved.x, move.x, v.x), v.y, stopped(moved.z, move.z, v.z)});
        const double used = length(moved);
        collided |= std::abs(moved.x - move.x) > lip || std::abs(moved.z - move.z) > lip;
        if (used < 1.e-7 || speed(moved) < 1.e-7) {
            v = {};
            sample(path, car, p, v, 1.);
            break;
        }
        if (incline) {
            const auto rest = speed(delta(p, target));
            const double height = out[1] ? target.y + rest : target.y - rest;
            if (height > p.y) {
                moved.y += height - p.y;
                p.y = height;
            }
        }
        face(car, moved);
        sample(path, car, p, v, std::min(length(moved), forces.cap));
        // What stops it does not lengthen the rest of its way, of which a
        // slope takes a little more than its line is long.
        left = left * factor * speed(toward) - (distance <= left * factor ? run : speed(move));
    } while (left > lip);
    if (!path.empty()) ctx.cart_path(e.id, std::move(path));
}

} // namespace circuit::gameplay::detail::cart
