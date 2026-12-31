// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include "../../src/gameplay/internal.hpp"
#include "../../src/runtime/strict_world.hpp"

namespace {
using namespace circuit::test;

CIRCUIT_TEST("nearest support keeps edge ties, holes and the floor before a horizontal move") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        dispenser::Rack rack(game, DimensionId::overworld);
        rack.step({ticket(23, {}, 1)});
        const auto state = rack.step({place({-1, -1, -1}, blocks::stone()), place({0, -1, -1}, blocks::stone()),
                                      place({-1, -1, 0}, blocks::stone()), place({0, -1, 0}, blocks::stone())});
        circuit::runtime::detail::StrictWorld world(rack.bundle, 23, {}, &state);
        const auto support = [&](Vec3 feet, Vec3 moved = {}) {
            return circuit::gameplay::detail::supporting_block(world, physics::box_at(feet, .6, 1.8), feet, moved);
        };
        require(support({.1, 0, .1}) == BlockPos{0, -1, 0}, "center closer than the other three");
        require(support({0, 0, 0}) == BlockPos{-1, -1, -1}, "tie on both axes");
        require(support({1.1, 0, .5}) == BlockPos{0, -1, 0}, "standing over an edge");
        require(!support({1.5, 0, .5}), "no floor under the box");
        require(support({1.5, 0, .5}, {1, 0, 0}) == BlockPos{0, -1, 0}, "fallback to the opening box");
    }
}
} // namespace
