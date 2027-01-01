// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/cow_contact.hpp"
#include "../../src/gameplay/cow_navigation.hpp"
#include "../support/check.hpp"
#include <array>
#include <cmath>
#include <limits>

namespace {
using namespace circuit::contracts;
using namespace circuit::gameplay::animal;
using circuit::test::require;

GroundView arena(int rise = 0) {
    return {{-64, 384}, [](ChunkPos) { return true; }, [rise](BlockPos p) {
        if (p.z < -3 || p.z > 3 || p.x < -5 || p.x > 6) return GroundCell::solid;
        return p.y < -56 + (p.x < 0 ? 0 : rise) ? GroundCell::solid : GroundCell::open;
    }};
}
Cow actor(std::uint64_t id, double x, int dy = 0) {
    return {{1, id}, {x, -56. + dy, 0.5}, {.in_love = 600, .no_ai = id != 1}};
}

CIRCUIT_TEST("cow sensors keep a willing partner across a divider and choose eligible cows in encounter order") {
    const auto me = actor(1, -0.5);
    std::array peers{actor(2, -3.5), actor(3, 1.5)};
    auto map = arena();
    map.read = [base = map.read](BlockPos p) { return p.x ? base(p) : GroundCell::solid; };
    const auto nearest = courtship_route(map, me, peers);
    require(nearest && nearest->target == peers[1].uuid && nearest->route.end == PathEnd::blocked,
            "a barrier can prevent walking without cancelling courtship");
    map = arena();
    require(courtship_route(map, me, peers, peers[0].uuid)->target == peers[0].uuid, "retained partner");
    peers[0].position.x = -2.5;
    require(courtship_route(map, me, peers)->target == peers[0].uuid, "ordered tie");
    std::swap(peers[0], peers[1]);
    require(courtship_route(map, me, peers)->target == peers[0].uuid, "changed encounter order");
    peers[0].timers.in_love = 0;
    require(courtship_route(map, me, peers, peers[0].uuid)->target == peers[1].uuid, "lost interest");
    peers[0].timers.age = 200;
    peers[1].timers.in_love = 0;
    require(courtship_route(map, me, peers)->target == circuit::entity::Uuid{}, "no willing adult");
    peers[0] = peers[1];
    require(!courtship_route(map, me, peers), "duplicate candidate");
}

CIRCUIT_TEST("cow walking checks willingness, availability and valid coordinates before advancing") {
    auto map = arena();
    auto me = actor(1, -2.5);
    const std::array others{actor(2, 3.5)};
    me.timers.no_ai = true;
    require(courtship_route(map, me, others)->target == circuit::entity::Uuid{}, "no path for disabled initiator");
    me.timers = {.age = -1};
    require(courtship_route(map, me, others)->target == circuit::entity::Uuid{}, "no calf courtship");
    me.timers = {.in_love = 600};
    const auto route = *courtship_route(map, me, others);
    map.available = [](ChunkPos p) { return p.x < 0; };
    map.read = [](BlockPos p) {
        require(p.x < 0, "never read the missing peer column");
        return p.y < -56 ? GroundCell::solid : GroundCell::open;
    };
    require(courtship_route(map, me, others, others[0].uuid)->target == circuit::entity::Uuid{}, "peer column is gone");
    CowMotion step{me.position};
    step.position.x = -0.451;
    step.velocity.x = 0.2;
    step.grounded = true;
    auto stale = route;
    stale.route.nodes.erase(stale.route.nodes.begin(), stale.route.nodes.begin() + 2);
    require(!walk_toward_cow(map, step, stale, WalkingInput::direct), "reject a sweep into the missing column");
    step.position.x = std::numeric_limits<double>::quiet_NaN();
    require(!walk_toward_cow(map, step, route, WalkingInput::direct), "reject nonfinite feet");
    me.position.y = 1e60;
    require(!courtship_route(map, me, others), "reject out-of-height feet before narrowing coordinates");
}

CowMotion walk(const GroundView& terrain, Cow self, Cow peer, WalkingInput input, int steps) {
    CowMotion motion{self.position};
    for (int i = 0; i < steps; ++i) {
        const auto route = courtship_route(terrain, self, std::span(&peer, 1));
        require(route && route->target == peer.uuid, "willing target");
        const auto next = walk_toward_cow(terrain, motion, *route, input);
        require(next.has_value(), "advance from a complete snapshot");
        motion = *next;
        self.position = motion.position;
    }
    return motion;
}

CIRCUIT_TEST("gravity-enabled cow approach uses measured ground input and traverses the seam in both directions") {
    for (auto input : {WalkingInput::damped, WalkingInput::direct}) {
        const auto fwd = [&](int steps) { return walk(arena(), actor(1, -2.5), actor(2, 3.5), input, steps); };
        const auto settled = fwd(2);
        require(settled.grounded && settled.position.x == -2.5, "settle before moving");
        const auto start = fwd(3);
        const double push = input == WalkingInput::damped ? 0.03920000253915745 : 0.04000000119209268;
        require(std::abs(start.position.x + 2.5 - push) < 1e-12 && start.velocity.z == 0., "first measured impulse");
        const int edge = input == WalkingInput::damped ? 33 : 32;
        require(fwd(edge - 1).position.x < 0 && fwd(edge).position.x >= 0, "eastward crossing");
        const auto back = [&](int steps) { return walk(arena(), actor(1, 3.5), actor(2, -2.5), input, steps); };
        require(back(edge + 10).position.x >= 0 && back(edge + 11).position.x < 0, "westward crossing");
        require(back(3).velocity.z > 0 && back(3).velocity.z < 0.000003, "heading quantization leaves a small transverse velocity");
    }
}

CIRCUIT_TEST("cow step, fall and protected approach stop at supported terrain") {
    for (auto input : {WalkingInput::damped, WalkingInput::direct}) {
        for (int delta : {-4, -3, -2, -1, 1, 2}) {
            const auto final = walk(arena(delta), actor(1, -2.5), actor(2, 3.5, delta), input, 52);
            const bool reachable = delta >= -3 && delta <= 1;
            require(final.grounded && final.position.y == -56. + (reachable ? delta : 0) &&
                        (final.position.x >= 0) == reachable, "reach a legal floor or remain on the ledge");
        }
    }
}

CIRCUIT_TEST("cow turns retain the current waypoint and reproduce the next approach step from a copy") {
    auto terrain = arena();
    terrain.read = [base = terrain.read](BlockPos p) {
        return p.x == 0 && p.z >= -1 && p.z <= 1 && p.y < -53 ? GroundCell::solid : base(p);
    };
    const auto other = actor(2, 3.5);
    for (auto profile : {WalkingInput::direct, WalkingInput::damped}) {
        auto me = actor(1, -2.5);
        CowMotion body{me.position};
        auto resume = [&](CowMotion state, int steps) {
            for (int i = 0; i < steps; ++i) {
                me.position = state.position;
                const auto heading = courtship_route(terrain, me, std::span(&other, 1), other.uuid);
                require(heading && heading->route.end == PathEnd::reached, "route around the wall");
                const auto next = walk_toward_cow(terrain, state, *heading, profile);
                require(next.has_value(), "step around the wall");
                state = *next;
            }
            return state;
        };
        const auto before = resume(body, 12);
        require(before.waypoint && before.yaw > 180 && before.velocity.z < 0, "turn toward the selected opening");
        const auto complete = resume(body, 58);
        require(complete.position.x >= 0 && complete == resume(before, 46), "continue from the copied steering state");
        auto invalid = before;
        invalid.waypoint->z = INT32_MAX;
        me.position = before.position;
        const auto heading = courtship_route(terrain, me, std::span(&other, 1));
        require(heading && !walk_toward_cow(terrain, invalid, *heading, profile), "refuse a malformed resume point");
    }
}

CIRCUIT_TEST("cow navigation refuses hazardous sweeps and invalid or unknown ground underfoot") {
    const auto me = actor(1, -0.5);
    const std::array other{actor(2, 2.5)};
    auto map = arena();
    auto route = courtship_route(map, me, other);
    require(route && route->route.end == PathEnd::reached, "unobstructed start");
    CowMotion body{me.position, {.2, 0, 0}, true};
    map.read = [base = map.read](BlockPos p) { return p.x == 0 && p.y == -56 ? GroundCell::barrier : base(p); };
    const auto blocked = walk_toward_cow(map, body, *route, WalkingInput::damped);
    require(!blocked && blocked.error() == NavigationError::unsupported, "unsupported material in stale route");
    map.read = [](BlockPos p) { return p.y < -56 ? GroundCell::solid : GroundCell::unknown; };
    const auto unknown = courtship_route(map, me, other);
    require(!unknown && unknown.error() == NavigationError::unavailable, "unknown feet are not air");
    map.read = [](BlockPos) { return GroundCell::solid; };
    require(!courtship_route(map, me, other), "solid body cannot advance");
}

CIRCUIT_TEST("mobile cow proposals cross the seam and carry a single interval counter to birth") {
    for (auto input : {WalkingInput::damped, WalkingInput::direct}) {
        const auto map = arena();
        for (bool reverse : {false, true}) {
            auto me = actor(1, reverse ? 3.5 : -2.5);
            std::array peers{actor(2, reverse ? -2.5 : 3.5)};
            CowMotion body{me.position};
            std::optional<Courtship> prior;
            const int crossing = (input == WalkingInput::damped ? 33 : 32) + (reverse ? 11 : 0);
            for (int i = 1; i <= 59; ++i) {
                const CowTurn decision{i % 2 == 1, reverse};
                const auto next = plan_cow_approach(map, me, peers, body, prior, decision, input);
                require(next && next->path == PathEnd::reached, "reachable partner");
                const auto again = plan_cow_approach(map, me, peers, body, prior, decision, input);
                require(again && again->motion == next->motion, "retry before committing a turn");
                require((next->motion.position.x < 0) == (reverse == (i >= crossing)), "measured crossing");
                if (i < 59) {
                    const auto* goal = std::get_if<Courtship>(&next->pairing);
                    require(goal && goal->target == peers[0].uuid && goal->elapsed == std::min(i - 1, 57),
                            "one interval per active turn");
                    prior = *goal;
                } else {
                    const auto* birth = std::get_if<Calving>(&next->pairing);
                    require(birth && birth->initiator == me.uuid && birth->target == peers[0].uuid &&
                                birth->position == me.position && birth->calf.age == -24000 && birth->cooldown == 6000 &&
                                birth->drop_experience == reverse && !next->motion.waypoint,
                            "last decision uses the position before walking and clears steering");
                    const auto pushed = birth_contact(birth->position, next->motion.position, next->motion.velocity);
                    require(pushed && pushed->calf.y == 0 &&
                                (input == WalkingInput::direct ? pushed->calf.x == 0 :
                                 (reverse ? pushed->calf.x > 0 : pushed->calf.x < 0)),
                            "calf velocity follows the final displacement");
                    me.timers = {.age = birth->cooldown};
                    peers[0].timers = {.age = birth->cooldown, .no_ai = true};
                }
                body = next->motion;
                me.position = body.position;
                me.timers = tick(me.timers)->timers;
                peers[0].timers = tick(peers[0].timers)->timers;
            }
            require(me.timers.age == 5999 && peers[0].timers.age == 5999, "parents still take their timer turns");
        }
    }
}

CIRCUIT_TEST("mobile cows keep encounter order and reset steering on a real change of mate") {
    auto me = actor(1, 0.5);
    std::array peers{actor(2, -4.5), actor(3, 5.5), actor(4, 3.5), actor(5, -2.5)};
    auto terrain = arena();
    CowMotion body{me.position, {0, -0.0784, 0}, true};
    const auto step = [&](std::optional<Courtship> prior, bool evaluate = true) {
        return plan_cow_approach(terrain, me, peers, body, prior, {evaluate, false}, WalkingInput::direct);
    };
    const auto first = step({});
    require(first && std::get<Courtship>(first->pairing).target == peers[2].uuid, "nearest from full list");
    std::swap(peers[2], peers[3]);
    require(std::get<Courtship>(step({})->pairing).target == peers[2].uuid, "first in a tie");
    const Courtship locked{peers[0].uuid, 41};
    body.waypoint = BlockPos{-1, -56, 0};
    const auto held = step(locked, false);
    require(held && held->motion.position.x < me.position.x &&
                std::get<Courtship>(held->pairing) == Courtship{locked.target, 42}, "retained target");
    terrain.available = [](ChunkPos p) { return p.x >= 0; };
    terrain.read = [read = terrain.read](BlockPos p) {
        require(p.x >= 0, "never materialize retired columns");
        return read(p);
    };
    const auto waiting = step(locked, false);
    require(waiting && !waiting->path && !waiting->motion.waypoint &&
                std::holds_alternative<std::monostate>(waiting->pairing), "lose target without consuming a new decision");
    const auto changed = step(locked);
    require(changed && changed->motion.position.x > me.position.x &&
                std::get<Courtship>(changed->pairing) == Courtship{peers[3].uuid, 0}, "new target and fresh waypoint");
    peers.back().uuid = peers[0].uuid;
    require(!step(locked), "even an off-screen duplicate conflicts");
}

CIRCUIT_TEST("mobile courtship rejects inconsistent steering snapshots and excludes unobserved mixed heights") {
    auto me = actor(1, 0.5);
    std::array peers{actor(2, 2.5)};
    const CowTurn decision{true, false};
    CowMotion body{me.position};
    const auto step = [&](std::optional<Courtship> prior = {}) {
        return plan_cow_approach(arena(), me, peers, body, prior, decision, WalkingInput::direct);
    };
    require(!step(Courtship{peers[0].uuid, 58}), "malformed interval");
    body.waypoint = BlockPos{1, -56, 0};
    require(!step(), "steering without a mate");
    body.waypoint.reset();
    body.position.x = 2;
    require(!step(), "stale location");
    body.position = me.position;
    peers[0].position.y += 1;
    const auto high = step();
    require(!high && high.error() == NavigationError::unsupported, "no calving across unsupported heights");
    peers[0].position.y -= 1;
    me.timers.no_ai = true;
    const auto idle = step();
    require(idle && !idle->path && idle->motion == body, "no gravity or steering attached to an inactive approach");
    body.velocity.z = std::numeric_limits<double>::infinity();
    require(!step(), "validate even idle proposals");
}

CIRCUIT_TEST("a nearby mate behind a wide lintel keeps the approach local on either axis") {
    for (bool along_x : {false, true}) for (int sign : {-1, 1}) {
        auto self = actor(1, 0.5), other = actor(2, 0.5);
        (along_x ? self.position.x : self.position.z) -= 3 * sign;
        (along_x ? other.position.x : other.position.z) += 3 * sign;
        const std::array peers{other};
        const auto course = [along_x](int span) {
            return GroundView{{-64, 384}, [](ChunkPos) { return true; }, [=](BlockPos p) {
                const auto axis = along_x ? p.x : p.z;
                const auto offset = along_x ? p.z : p.x;
                if (p.y < -56 || (axis == 0 && std::abs(offset) <= span && p.y > -56)) return GroundCell::solid;
                return GroundCell::open;
            }};
        };
        const auto start = block_of(self.position);
        const auto goal = block_of(other.position);
        const auto wide = course(7);
        const GroundLimits unbounded{{0.9F, 1.4F}, 1, 3, 12, 768};
        require(ground_path(wide, unbounded, start, goal).end == PathEnd::reached,
                "the detour exists inside the square");
        const auto route = courtship_route(wide, self, peers);
        require(route && route->target == other.uuid && route->route.end == PathEnd::blocked &&
                route->route.nodes.size() == 3, "the direct approach stops before the low ceiling");
        const auto short_wall = courtship_route(course(1), self, peers);
        require(short_wall && short_wall->route.end == PathEnd::reached, "a short detour remains available");
        for (auto input : {WalkingInput::damped, WalkingInput::direct}) {
            const auto stop = walk(wide, self, other, input, 50);
            require(sign * ((along_x ? stop.position.x : stop.position.z) - 0.5) < 0 &&
                    std::abs((along_x ? stop.position.z : stop.position.x) - 0.5) < 0.1,
                    "advance to the wall without starting a remote detour");
        }
    }
}

CIRCUIT_TEST("walking directions retain observed turns on a diagonal and on both sides of a trigonometric boundary") {
    const GroundView floor{{-64, 384}, [](ChunkPos) { return true; }, [](BlockPos p) {
        return p.y < -56 ? GroundCell::solid : GroundCell::open;
    }};
    auto first = actor(1, 61.25), other = actor(2, 67.25);
    first.position.z = other.position.z = 31.25;
    for (auto profile : {WalkingInput::damped, WalkingInput::direct}) {
        const auto off_center = walk(floor, first, other, profile, 3);
        require(off_center.yaw == 281.30988F && off_center.velocity.z > 0, "heading to the center of a cell");
        const auto north = walk(floor, Cow{{1, 1}, {31.5, -56, -29.5}, {.in_love = 600}},
                               Cow{{1, 2}, {31.5, -56, -35.5}, {.in_love = 600, .no_ai = true}}, profile, 18);
        const auto direct = profile == WalkingInput::direct;
        require(north.yaw == (direct ? 177.19293F : 177.26376F) &&
                std::abs(north.position.x - (direct ? 31.54096511569768 : 31.54103737042473)) < 1e-10 &&
                std::abs(north.velocity.z - (direct ? -0.04804462120811867 : -0.04708630030431921)) < 1e-10,
                "the northbound correction uses the observed motion bin");
        auto divider = floor;
        divider.read = [base = divider.read](BlockPos p) {
            return p.x == -32 && p.z >= -7 && p.z <= 0 && p.y < -53 ? GroundCell::solid : base(p);
        };
        auto a = actor(1, -35.5), b = actor(2, -29.5);
        a.position.z = b.position.z = -0.5;
        const auto turn = walk(divider, a, b, profile, 29);
        require(turn.yaw == (direct ? 313.4522F : 313.2696F) &&
                std::abs(turn.position.z - (direct ? 0.4816387053495886 : 0.4561792510867622)) < 1e-10,
                "a forced positive detour keeps both the bearing and position");
    }
}

CIRCUIT_TEST("coasting uses loaded swept columns even below the build interval") {
    auto map = arena();
    unsigned probes = 0;
    map.available = [](ChunkPos p) { return p.x == 0; };
    map.read = [&](BlockPos p) {
        require(p.y >= -64 && p.x < 16, "never ask for absent terrain");
        ++probes;
        return GroundCell::open;
    };
    CowMotion flight{{8.5, -63.75, 4.5}, {0, -2, 0}, false, 90};
    const auto first = coast_cow(map, flight);
    require(first && first->position.y == -65.75 && first->velocity.y == (-2. - .08) * .98F && probes,
            "swept air at the floor");
    flight.position = {15.5, -68, 4.5};
    flight.velocity.x = .125;
    const auto reads = probes;
    const auto edge = coast_cow(map, flight);
    require(!edge && edge.error() == NavigationError::unavailable && probes == reads,
            "reject the missing edge of the body, even below the surface");
    map.available = [](ChunkPos) { return true; };
    const auto next = coast_cow(map, flight);
    require(next && next->position.x == 15.625 && next->position.y == -70 && probes == reads,
            "horizontal owner checks still run without probing out-of-world states");
    flight.waypoint = BlockPos{1, -65, 4};
    require(!coast_cow(map, flight), "an invalid waypoint still cannot be discarded silently");
    flight.waypoint.reset();
    flight.velocity.y = -65;
    require(!coast_cow(map, flight), "do not exceed the persisted velocity bound");
}

CIRCUIT_TEST("walking sheep and chickens start at distinct observed node boundaries") {
    auto map = arena();
    for (auto species : {AnimalSpecies::chicken, AnimalSpecies::sheep}) {
        const bool bird = species == AnimalSpecies::chicken;
        for (const auto input : {WalkingInput::damped, WalkingInput::direct}) {
            const auto advance = [&](double x) {
                auto me = actor(1, x);
                std::array peers{actor(2, 3.5)};
                me.species = peers[0].species = species;
                if (bird) me.timers.egg_lay_time = peers[0].timers.egg_lay_time = 6800;
                const CowMotion body{me.position, {0, -0.08 * 0.98F, 0}, true, 0};
                auto update = plan_cow_approach(map, me, peers, body, {}, {true, false}, input).value();
                require(update.motion.grounded && update.motion.position.y == me.position.y &&
                        std::holds_alternative<Courtship>(update.pairing), "level-ground courtship");
                return update.motion.position.x;
            };
            const double boundary = bird ? 2. : 2.5 - 0.45F;
            const auto just_inside = std::nextafter(boundary, 3.);
            const auto just_outside = std::nextafter(boundary, 1.);
            require(advance(just_inside) == just_inside && advance(just_outside) > just_outside,
                    "adjacent approach samples cross the observed threshold");
            require((advance(boundary) == boundary) == bird, "only the chicken stays on its exact boundary");
            const double expected = bird
                ? (input == WalkingInput::damped ? 0.061250001192092896 : 0.0625)
                : (input == WalkingInput::damped ? 0.05184200455415322 : 0.0529000019192698);
            require(std::abs(advance(1.875) - 1.875 - expected) < 1e-14, "measured movement attribute and input");
        }
    }
}

CIRCUIT_TEST("chicken capability and body height govern the whole dry approach") {
    auto map = arena();
    map.read = [read = map.read](BlockPos p) {
        return p.y == -55 ? GroundCell::solid : read(p);
    };
    const Vec3 feet{.5, -56, .5};
    const auto bird = AnimalSpecies::chicken;
    require(has_walking_floor(map, feet, bird) && !has_walking_floor(map, feet, AnimalSpecies::sheep),
            "check the current adult footprint including its head");
    auto falling = coast_cow(map, {feet}, bird).value();
    require(!falling.grounded && falling.velocity.y == -0.04704000091552734, "first airborne tick");
    falling = coast_cow(map, falling, bird).value();
    require(falling.grounded && falling.velocity.y == -0.0784000015258789, "settles on stone");
    require(!coast_cow(map, {feet}, AnimalSpecies{}), "no unknown footprint");
    auto me = actor(1, .5);
    std::array peers{actor(2, 3.5)};
    me.species = peers[0].species = bird;
    require(!courtship_route(map, me, peers), "egg timer cannot be absent from a bird");
    me.timers.egg_lay_time = peers[0].timers.egg_lay_time = 6800;
    require(courtship_route(map, me, peers)->route.end == PathEnd::reached, "bird fits under a low ceiling");
    peers[0].species = AnimalSpecies::sheep;
    peers[0].timers.egg_lay_time.reset();
    require(!courtship_route(map, me, peers), "different species remain incompatible");
}
CIRCUIT_TEST("walking flocks start a leg on a decision turn regardless of the stationary mate's heading") {
    const auto map = arena();
    for (auto species : {AnimalSpecies::chicken, AnimalSpecies::sheep})
        for (auto input : {WalkingInput::damped, WalkingInput::direct})
            for (int sign : {-1, 1}) for (bool first : {true, false}) {
                auto me = actor(1, .5 - sign * 1.5625);
                std::array peers{actor(2, .5 + sign * 1.5625)};
                me.species = peers[0].species = species;
                if (species == AnimalSpecies::chicken)
                    me.timers.egg_lay_time = peers[0].timers.egg_lay_time = 6800;
                const auto start = me.position;
                CowMotion body{start};
                std::optional<Courtship> prior;
                for (int step = 1; step <= 5; ++step) {
                    const bool decide = step == 1 || ((step % 2 == 1) == first);
                    const auto leg = plan_cow_approach(map, me, peers, body, prior, {decide, false}, input).value();
                    prior = std::get<Courtship>(leg.pairing);
                    body = leg.motion;
                    if (step < (first ? 3 : 4)) require(body.position == start, "wait for a grounded decision");
                    else require((body.position.x - me.position.x) * sign > 0, "advance and retain a running leg");
                    me.position = body.position;
                }
            }
}

CIRCUIT_TEST("wheat routes climb or drop a single loaded step without routing through a hole") {
    for (const auto species : {AnimalSpecies::cow, AnimalSpecies::sheep}) {
        for (const auto input : {WalkingInput::damped, WalkingInput::direct}) {
            const CowMotion body{{-3.5, -56, 0.5}, {0., -.0784, 0.}, true};
            for (int rise : {-1, 1}) {
                const Vec3 goal{3.5, -56. + rise, 0.5};
                auto terrain = arena(rise);
                auto motion = body;
                bool airborne = false;
                for (int i = 0; i < 55; ++i) {
                    const auto next = follow_food(terrain, motion, goal, input, species);
                    require(next.has_value(), "every leg ends over known ground");
                    if (!next->grounded && !airborne) {
                        const double first = rise > 0 ? 0.42F : -0.08 * 0.98F;
                        require(std::abs(next->position.y - motion.position.y - first) < 1e-8,
                                "measured takeoff or loss of contact");
                        airborne = true;
                    }
                    motion = *next;
                    if (airborne && motion.grounded && motion.position.x > 0.5) break;
                }
                require(airborne && motion.grounded && motion.position.x > 0.5 && motion.position.y == goal.y,
                        "crossed the column boundary onto the requested level");
                terrain.available = [](ChunkPos p) { return p.x < 0; };
                terrain.read = [floor = terrain.read](BlockPos p) {
                    require(p.x < 0, "no block read on the unloaded side");
                    return floor(p);
                };
                require(!follow_food(terrain, body, goal, input, species), "no route into an unknown column");
            }
            auto gap = arena();
            gap.read = [floor = gap.read](BlockPos p) { return p.x == 0 ? GroundCell::open : floor(p); };
            require(!follow_food(gap, body, {3.5, -56, 0.5}, input, species), "never steer over missing support");
            for (int rise : {-2, 2})
                require(!follow_food(arena(rise), body, {3.5, -56. + rise, 0.5}, input, species),
                        "no larger food step");
            auto barrier = arena(1);
            barrier.read = [floor = barrier.read](BlockPos p) {
                return p.x == -1 && p.y == -54 ? GroundCell::solid : floor(p);
            };
            require(!follow_food(barrier, body, {3.5, -55, 0.5}, input, species), "insufficient headroom");
            auto detour = arena(1);
            detour.read = [floor = detour.read](BlockPos p) {
                return p.x == -2 && !p.z ? GroundCell::solid : floor(p);
            };
            require(follow_food(detour, body, {3.5, -55, 0.5}, input, species).has_value(),
                    "a clear route around a post can still reach the step");
        }
    }
}

CIRCUIT_TEST("a sheep following wheat holds its jump bearing until it resumes ground steering") {
    for (const auto input : {WalkingInput::damped, WalkingInput::direct}) {
        const auto terrain = arena(1);
        const auto next = [&](CowMotion motion) {
            return follow_food(terrain, motion, {3.5, -55, 0.5}, input, AnimalSpecies::sheep).value();
        };
        auto motion = next({{-.49, -56, .52}, {.075, -.0784, 0}, true, 270});
        require(!motion.grounded && motion.velocity.y > 0 && motion.yaw != 270, "turn toward the higher cell");
        const auto launch = motion.yaw;
        for (int i = 0; i < 12 && !motion.grounded; ++i) {
            motion = next(motion);
            require(motion.yaw == launch, "no airborne correction");
        }
        require(motion.grounded && motion.position.y == -55 && !motion.waypoint,
                "land with the next ground leg still pending");
        motion = next(motion);
        require(motion.yaw == launch && motion.waypoint && next(motion).yaw != launch, "resume ground steering");
    }
}


CIRCUIT_TEST("creature air consumes pending displacement after steering and before gravity") {
    using circuit::gameplay::CreatureDrag;
    constexpr auto species = AnimalSpecies::cow;
    const auto terrain = arena();
    for (auto contact : {CreatureDrag::sweet_berry_bush, CreatureDrag::powder_snow, CreatureDrag::cobweb}) {
        const float horizontal = contact == CreatureDrag::sweet_berry_bush ? .8f :
                                 contact == CreatureDrag::powder_snow ? .9f : .25f;
        const float vertical = contact == CreatureDrag::sweet_berry_bush ? .75f :
                               contact == CreatureDrag::powder_snow ? 1.5f : .05f;
        CowMotion body{{-3.5, -56, .5}, {.25 * .91f, .125 * .98f, -.125 * .91f}, false};
        body.contact = contact;
        const auto moved = coast_cow(terrain, body, species);
        const Vec3 expected{body.position.x + body.velocity.x * horizontal,
                            body.position.y + body.velocity.y * vertical,
                            body.position.z + body.velocity.z * horizontal};
        require(moved && moved->position == expected && moved->velocity == Vec3{0., -.08 * .98f, 0.} &&
                moved->contact == CreatureDrag::none, "consume once and apply the current gravity");
        body.velocity = {0, -.0784, 0};
        body.grounded = true;
        const auto walk = follow_food(terrain, body, {3.5, -56, .5}, WalkingInput::direct, species);
        require(walk && walk->position.x == body.position.x + .0625 * horizontal && walk->grounded &&
                walk->velocity == Vec3{0., -.08 * .98f, 0.}, "the full steering impulse is constrained");
    }
}

CIRCUIT_TEST("creature air applies supported frost before the visible movement multipliers") {
    using circuit::gameplay::AnimalMotionEffects;
    namespace effects = circuit::gameplay::effects;
    namespace attributes = circuit::gameplay::attributes;
    const std::vector<effects::Effect> active{{0, {{1, 100}}}, {1, {{1, 100}}}, {7, {{0, 40}}}};
    const auto cold = AnimalMotionEffects::read(active, 0, 137);
    const auto modifier = cold.frost_modifier();
    require(modifier && modifier->id == "powder_snow" && modifier->operation == attributes::Operation::add_value &&
            modifier->amount == -.04892857000231743, "captured movement modifier after two ticks of thaw");
    const auto base = static_cast<double>(.23f) + modifier->amount;
    const auto expected = base * (1. + cold.speed_modifier()->amount) * (1. + cold.slowness_modifier()->amount);
    const auto warm = AnimalMotionEffects::read(active);
    require(cold.movement_speed(.23f, 1.1) == static_cast<float>(expected * 1.1) &&
            cold.safe_fall_distance() == warm.safe_fall_distance() && cold.jump_velocity() == warm.jump_velocity(),
            "additive movement change has no effect on jumping");
    require(AnimalMotionEffects::read(active, 0, INT32_MIN) == warm &&
            AnimalMotionEffects::read(active, 0, INT32_MAX).frost_modifier()->amount == -.05f,
            "the level used by attributes is bounded even for imported counts");
}

CIRCUIT_TEST("animal movement effects combine before rounding all four adult food speeds") {
    using circuit::gameplay::AnimalMotionEffects;
    using enum AnimalSpecies;
    // Observed displacement minus previous velocity on a level approach.
    // Each half records the two release profiles in order.
    struct Sample {
        AnimalMotionEffects active;
        std::array<double, 3> damped, direct; // cow or chicken, pig, sheep
    };
    constexpr Sample trials[]{
        {{}, {.0612500011920929, .0882000123739246, .0627288150224019},
             {.0625, .0900000071525575, .0640089955363274}},
        {{1}, {.0882000123739246, .1270080092353821, .0903295133930584},
              {.0900000071525575, .1296000102996829, .0921729680490878}},
        {{2}, {.1200499961197377, .1728720167427068, .1229484973736026},
              {.1224999958276748, .1764000140190128, .1254576439183810}},
        {{0, 1}, {.0442531296357514, .0637244983767270, .0453215718787283},
                 {.0451562525331973, .0650249975681305, .0462465011976933}},
        {{0, 4}, {.0097999991595743, .0141119980816840, .0100366116039503},
                 {.0099999988079071, .0143999975681305, .0102414398890115}},
        {{1, 1}, {.0637244983767269, .0917632776624867, .0652630695964722},
                 {.0650249975681304, .0936359964981082, .0665949678773083}},
        {{1, 8}, {}, {}}
    };
    const auto terrain = arena();
    for (const auto input : {WalkingInput::damped, WalkingInput::direct}) {
        for (const auto species : {cow, chicken, pig, sheep}) for (const auto& trial : trials) {
            CowMotion motion{{-3.5, -56, .5}, {0., -.0784, 0.}, true};
            motion.effects = trial.active;
            const auto moved = follow_food(terrain, motion, {3.5, -56, .5}, input, species);
            const auto& expected = input == WalkingInput::damped ? trial.damped : trial.direct;
            const auto stride = expected[species == pig ? 1 : species == sheep ? 2 : 0];
            require(moved && std::abs(moved->position.x - motion.position.x - stride) < 2e-14,
                    "the goal ratio precedes float rounding and the older profile damps input");
        }
        for (auto level : {15, 16, 20, 25}) {
            CowMotion motion{{-3.5, -56, .5}, {0., -.0784, 0.}, true};
            motion.effects.speed = static_cast<std::uint16_t>(level);
            const auto moved = follow_food(terrain, motion, {3.5, -56, .5}, input, cow);
            const double expected = level == 15 ? (input == WalkingInput::damped ? .98f : 1.f) :
                                    level == 16 ? 1.0500000715255737 : level == 20 ? 1.25 : 1.5;
            require(moved && std::abs(moved->position.x - motion.position.x - expected) < 2e-14,
                    "forward input stops growing at one, the speed attribute still scales it");
        }
    }
}

CIRCUIT_TEST("animal movement effects boost the first upward step and preserve dormant levels") {
    using circuit::gameplay::AnimalMotionEffects;
    namespace effects = circuit::gameplay::effects;
    std::vector<effects::Effect> active{{0, {{1, 1}, {0, 40}}}, {1, {{2, 40}}}, {7, {{0, 40}}}};
    require(AnimalMotionEffects::read(active) == AnimalMotionEffects{2, 3, 1}, "only the strongest layer");
    effects::tick(active[0]);
    require(AnimalMotionEffects::read(active) == AnimalMotionEffects{1, 3, 1}, "resume at the next level");
    for (const auto input : {WalkingInput::damped, WalkingInput::direct}) {
        for (auto species : {AnimalSpecies::cow, AnimalSpecies::pig, AnimalSpecies::sheep, AnimalSpecies::chicken}) {
            for (std::uint16_t level : std::array<std::uint16_t, 3>{0, 1, 3}) {
                auto terrain = arena(1);
                CowMotion body{{-1.5, -56, .5}, {0., -.0784, 0.}, true};
                body.effects.jump_boost = level;
                for (int i = 1; i <= 16; ++i) {
                    const auto next = follow_food(terrain, body, {3.5, -55, .5}, input, species);
                    require(next.has_value(), "reachable dry rise");
                    body = *next;
                    if (!body.grounded) break;
                }
                const double expected = level == 0 ? .42f : level == 1 ? .52f : .72f;
                require(!body.grounded && body.position.y == -56. + expected, "the first upward displacement");
            }
        }
    }
}

} // namespace
