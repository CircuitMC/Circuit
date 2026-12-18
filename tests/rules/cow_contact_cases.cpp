// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/cow_contact.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace {
using namespace circuit::gameplay::animal;
using circuit::test::require;
using circuit::contracts::Vec3;
using Pair = std::array<ContactCow, 2>;

Pair adults(double x, double z = 0) {
    auto cow = [](std::uint64_t id, Vec3 feet) {
        return ContactCow{{{1, id}, feet, {.age = 800, .no_ai = true}}, {}, true, false};
    };
    return {cow(10, {0, -60, 0}), cow(4, {x, -60, z})};
}

CIRCUIT_TEST("stationary adult cows receive opposite impulses during each ordered turn") {
    constexpr double twice = 0.09354143606322453;
    constexpr double damped = 0.09260602170259227;
    for (const auto drag : {StationaryDrag::damped, StationaryDrag::none}) {
        const double later = drag == StationaryDrag::damped ? damped : twice;
        auto both = adults(.875, -.875);
        auto forward = stationary_contact(both, drag).value();
        require(forward[0] == Vec3{-twice, 0, twice} && forward[1] == Vec3{later, 0, -later}, "diagonal impulses");
        std::ranges::reverse(both);
        const auto reverse = stationary_contact(both, drag).value();
        require(reverse[0] == Vec3{twice, 0, -twice} && reverse[1] == Vec3{-later, 0, later}, "caller order");
    }
}

CIRCUIT_TEST("stationary cow contact measures the largest axis and excludes the width") {
    constexpr double width = dimensions(circuit::contracts::AnimalSpecies::cow, 0)->width;
    auto receives = [](double gap) {
        auto result = stationary_contact(adults(0, gap), StationaryDrag::none).value();
        return result[0].z < 0 && result[1].z > 0;
    };
    require(receives(std::nextafter(width, 0.)) && !receives(width) && !receives(std::nextafter(width, 1.)),
            "strict width edge");
    constexpr double minimum = 0.01F;
    require(!receives(std::nextafter(minimum, 0.)) && receives(minimum) && receives(std::nextafter(minimum, 1.)),
            "inclusive lower edge");
    require(!receives(0) && !receives(.009) && receives(.01), "coincidence and small gaps");
    auto diagonal = adults(.009, .009);
    require(stationary_contact(diagonal, StationaryDrag::none).value() == std::array<Vec3, 2>{},
            "diagonal length alone does not induce a response");
    auto skew = adults(-.875, .4);
    auto result = stationary_contact(skew, StationaryDrag::none).value();
    require(result[0].x == .09354143606322453 && result[0].z < 0 && result[1].z == -result[0].z,
            "skew overlap beyond the radial width");
}

CIRCUIT_TEST("separation retains a stationary cow's motion and distinguishes drag from reload") {
    auto separated = adults(1.25);
    separated[0].velocity = {10, -1.125, -4.25};
    separated[1].velocity = {64, -64, 0};
    const auto still = stationary_contact(separated, StationaryDrag::none).value();
    require(still[0] == separated[0].velocity && still[1] == separated[1].velocity, "inclusive application limit");
    // Avoid adding positive zero to a component with no impulse.
    auto untouched = adults(.875);
    untouched[1].velocity.z = -0.0;
    require(std::signbit(stationary_contact(untouched, StationaryDrag::none).value()[1].z),
            "signed zero on the unforced axis");
    const auto damped = stationary_contact(separated, StationaryDrag::damped).value();
    require(damped[0] == Vec3{10 * .98, -1.125 * .98, -4.25 * .98}, "motion decays along all axes");

    // These are already valid runtime velocities. Contact can carry an
    // axis across ten. A true reload is a separate operation.
    constexpr double half = .046770718031612264;
    for (const auto target : {std::nextafter(10., 0.), 10., std::nextafter(10., 11.)}) {
        auto pair = adults(0, .875);
        const double initial = (target - half) - half;
        pair[0].velocity = {4.25, 1.125, -initial};
        pair[1].velocity = {-4.25, 1.125, initial};
        const auto after = stationary_contact(pair, StationaryDrag::none).value();
        require(after[0] == Vec3{4.25, 1.125, -target} && after[1] == Vec3{-4.25, 1.125, target},
                "preserve finite motion and leave other components alone");
    }
}

CIRCUIT_TEST("a stationary contact step never clips motion or commits half of an overflowing pair") {
    auto both = adults(.875);
    both[1].velocity.z = 65;
    require(!stationary_contact(both, StationaryDrag::damped), "reject before drag can hide a bad input");
    both[1].velocity = {63.94, 0, 0};
    const auto second = stationary_contact(both, StationaryDrag::none);
    require(!second && second.error() == ContactError::capacity && both[1].velocity.x == 63.94,
            "only the second impulse crosses the bound");
    both = adults(.875);
    for (int i = 0; i < 684; ++i) {
        const auto motion = stationary_contact(both, StationaryDrag::none).value();
        both[0].velocity = motion[0];
        both[1].velocity = motion[1];
    }
    require(both[0].velocity.x == -63.98234226724405, "in-range motion remains unquantized");
    const auto result = stationary_contact(both, StationaryDrag::none);
    require(!result && result.error() == ContactError::capacity, "step 685 crosses the application limit");
    require(both[0].velocity.x == -63.98234226724405 && both[1].velocity.x == 63.98234226724405,
            "both inputs preserved");
    both = adults(.875);
    for (int i = 0; i < 690; ++i) {
        const auto motion = stationary_contact(both, StationaryDrag::damped).value();
        both[0].velocity = motion[0];
        both[1].velocity = motion[1];
    }
    require(both[0].velocity.x == -4.677067673007046, "damped accumulation");
}

CIRCUIT_TEST("stationary cow contact rejects unsupported pairs before applying a response") {
    auto refused = [](auto alter) {
        auto pair = adults(.5);
        alter(pair[0], pair[1]);
        return !stationary_contact(pair, StationaryDrag::damped);
    };
    require(refused([](auto& a, auto& b) { a.body.uuid = b.body.uuid; }), "one identity");
    require(refused([](auto& a, auto&) { a.body.uuid = {}; }), "missing identity");
    require(refused([](auto& a, auto&) { a.body.position.y += 1; }), "unequal heights");
    require(refused([](auto& a, auto&) { a.body.timers.age = -1; }), "juvenile");
    require(refused([](auto& a, auto&) { a.body.timers.in_love = 1; }), "positive love timer");
    require(refused([](auto& a, auto&) { a.body.timers.egg_lay_time = 1; }), "egg timer");
    require(refused([](auto& a, auto&) { a.body.timers.no_ai = false; }), "AI");
    require(refused([](auto& a, auto&) { a.no_gravity = false; }), "gravity");
    require(refused([](auto& a, auto&) { a.on_ground = true; }), "grounded");
    for (auto invalid : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        require(refused([&](auto&, auto& b) { b.body.position.z = invalid; }), "invalid position");
        require(refused([&](auto& a, auto&) { a.velocity.x = invalid; }), "invalid motion");
    }
    require(refused([](auto&, auto& b) { b.velocity.z = -std::nextafter(64., 65.); }), "invalid input speed");
    require(!stationary_contact(adults(.5), static_cast<StationaryDrag>(255)), "unknown drag");
}

CIRCUIT_TEST("a newborn receives one reciprocal impulse at the parent's measured pre-step feet") {
    const Vec3 start{-30.868400533167858, -56, -32.5}, end{-30.854346260262133, -56, -32.5};
    const auto pushed = birth_contact(start, end, {0.007673633897837839, -0.0784000015258789, 0});
    require(pushed && pushed->calf == Vec3{-0.005927536023630402, 0, 0} &&
                pushed->parent == Vec3{0.013601169921468242, -0.0784000015258789, 0}, "one impulse, no calf drag");
    const auto back = birth_contact(end, start, {});
    require(back && back->calf.x == -pushed->calf.x && back->parent.x == pushed->calf.x, "opposite direction");
    const auto tiny = birth_contact(start, {start.x - .007830238, -56, -32.5}, pushed->parent);
    require(tiny && tiny->calf == Vec3{} && tiny->parent == pushed->parent, "short displacement has no impulse");
    const auto diagonal = birth_contact({.02, 0, .01}, {}, {});
    require(diagonal && diagonal->calf.x == 2 * diagonal->calf.z &&
                diagonal->parent.z == -diagonal->calf.z && diagonal->parent.x == -diagonal->calf.x,
            "diagonal transfer preserves the horizontal sum");
}

CIRCUIT_TEST("birth contact rejects unrelated bodies, malformed vectors and excessive post-contact speed") {
    require(!birth_contact({}, {0, .01, 0}, {}), "different heights");
    require(!birth_contact({}, {0, 0, .8}, {}), "calf does not overlap parent");
    require(!birth_contact({}, {}, {0, std::numeric_limits<double>::quiet_NaN(), 0}), "nonfinite velocity");
    require(!birth_contact({std::numeric_limits<double>::infinity(), 0, 0}, {}, {}), "nonfinite origin");
    const auto overflow = birth_contact({}, {.1, 0, 0}, {64, 0, 0});
    require(!overflow && overflow.error() == ContactError::capacity, "do not silently clamp the parent");
}

CIRCUIT_TEST("ordered moving and stationary partners exchange impulses using adult species width") {
    using circuit::contracts::AnimalSpecies;
    auto pair = adults(.875);
    for (auto& adult : pair) {
        adult.body.timers.age = 0;
        adult.body.timers.in_love = 600;
        adult.body.species = AnimalSpecies::sheep;
    }
    pair[0].no_gravity = pair[0].body.timers.no_ai = false;
    require(!mobile_contact(pair), "stationary targets cannot enter the two-mobile shortcut");
    const auto first = mixed_contact(pair, StationaryDrag::none).value();
    require(first[0].x < 0 && first[1].x == -first[0].x, "one equal and opposite impulse");
    pair[0].velocity = first[0];
    pair[1].velocity = first[1];
    std::ranges::reverse(pair);
    const auto older = mixed_contact(pair, StationaryDrag::damped).value();
    const auto newer = mixed_contact(pair, StationaryDrag::none).value();
    require(older[0].x == first[1].x * 0.98 + first[1].x && newer[0].x == first[1].x * 2 &&
            older[1].x == newer[1].x && older[1].x == first[0].x * 2, "damping on the stationary turn only");
    pair[0].body.species = AnimalSpecies::chicken;
    pair[0].body.timers.egg_lay_time = 6000;
    require(!mixed_contact(pair, StationaryDrag::none), "different species");
    pair[1].body.species = AnimalSpecies::chicken;
    require(!mixed_contact(pair, StationaryDrag::none), "missing peer timer");
    pair[1].body.timers.egg_lay_time = 6000;
    require(mixed_contact(pair, StationaryDrag::none) == std::array{first[1], first[0]},
            "narrow bodies no longer overlap at this distance");
    require(!birth_contact({0, -60, 0}, {.4, -60, 0}, {}, AnimalSpecies::chicken) &&
            birth_contact({0, -60, 0}, {.4, -60, 0}, {}, AnimalSpecies::sheep), "offspring width follows species");
}
} // namespace
