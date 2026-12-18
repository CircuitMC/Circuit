// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/cow_breeding.hpp"
#include <limits>

namespace {
using namespace circuit::gameplay;
using namespace circuit::gameplay::animal;
using circuit::test::require;

Entity mature(std::uint64_t id, double x) {
    Entity cow{EntityKind::cow};
    cow.assign_spawn_id({id});
    cow.uuid = {8, id};
    cow.position = {x, -56, 0.5};
    cow.last_tick = 24;
    cow.animal().no_gravity = false;
    cow.animal().activity.origin = CowOrigin::born;
    cow.animal().timers = {.in_love = 600};
    return cow;
}

CIRCUIT_TEST("mobile steering belongs to one mature body, active tick and persistent target") {
    const circuit::contracts::WorldShape world{-64, 384};
    auto cow = mature(1, -2.5);
    const auto target = mature(2, 3.5);
    auto& brain = cow.animal().activity;
    const auto accepts = [&](const CowSteering& state) { return matches_steering(cow, state, world); };
    CowSteering steering{cow.uuid, {}, cow.last_tick};
    require(accepts(steering) && !accepts({}), "initial state needs a bound identity");
    steering.waypoint = BlockPos{-2, -56, 0};
    require(!accepts(steering), "waypoint without a mate");
    brain.next = CowDecision::evaluate;
    brain.target = target.uuid;
    require(!accepts(steering), "retargeting invalidates old steering");
    steering.target = target.uuid;
    require(accepts(steering), "resume a valid turn");
    cow.id = {388};
    require(accepts(steering), "a changed runtime number preserves the binding");
    auto bad = steering;
    bad.owner = target.uuid;
    require(!accepts(bad), "other animal's steering");
    bad = steering;
    bad.yaw = std::numeric_limits<float>::quiet_NaN();
    require(!accepts(bad), "nonfinite angle");
    bad = steering;
    bad.waypoint->y = 320;
    require(!accepts(bad), "out of bounds waypoint");
    ++cow.last_tick;
    require(!accepts(steering), "already advanced");
    --cow.last_tick;
    cow.animal().timers = {.age = -1};
    brain.restart();
    steering = {cow.uuid, {}, cow.last_tick};
    require(!accepts(steering), "still growing");
    cow.animal().timers = {};
    cow.animal().no_gravity = true;
    brain.origin = CowOrigin::controlled;
    require(!accepts(steering), "a zero speed control stays in its own path");
}
} // namespace
