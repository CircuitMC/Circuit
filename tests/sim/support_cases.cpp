// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include "../../src/gameplay/collision_cells.hpp"
#include "../../src/gameplay/internal.hpp"
#include "../../src/runtime/strict_world.hpp"

namespace {
using namespace circuit::test;

CIRCUIT_TEST("movement boxes keep complete hits, overhangs and the rail support exception") {
    const auto bounds = [](const auto& b) {
        return std::array{b.min_x, b.min_y, b.min_z, b.max_x, b.max_y, b.max_z};
    };
    constexpr registry::Box cube{0, 0, 0, 1, 1, 1};
    for (auto game : {"1.21.4", "1.21.8"}) {
        for (const auto air : {blocks::air(), blocks::cave_air(), blocks::void_air()})
            require(physics::collision_boxes(air, game).empty(), "air has no collision");
        const auto stone = physics::collision_boxes(blocks::stone(), game);
        require(stone.size() == 1 && bounds(stone.front()) == bounds(cube), "stone is one full cube");
    }

    const physics::Aabb area{0, 0, 0, 1.5, .75, .75};
    const std::array parts{registry::Box{.75, 0, 0, 1, 1, 1}, registry::Box{0, 0, 0, .25, 1, 1}};
    const registry::Box tall{0, 0, 0, 1, 1.5, 1};
    const auto shapes = [&](BlockPos p) -> std::span<const registry::Box> {
        if (p == BlockPos{1, 0, 0}) return parts; // only the second part hits
        if (p == BlockPos{0, -1, 0}) return {&tall, 1};
        return {&cube, 1};
    };
    for (const auto support : std::array<std::optional<BlockPos>, 3>{std::nullopt, BlockPos{}, BlockPos{1, 0, 0}}) {
        auto grouped = physics::colliders(area, shapes);
        std::erase_if(grouped, [&](const auto& cell) { return support == cell.pos; });
        const auto actual = physics::movement_boxes(area, shapes, support);
        require(std::ranges::equal(actual, physics::flatten(grouped), {}, bounds, bounds), "same axes and order");
    }
}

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
