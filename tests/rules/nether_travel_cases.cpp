// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/nether_travel.hpp"
#include <array>
#include <cmath>
#include <map>

namespace {
using namespace circuit::gameplay;
using namespace circuit::gameplay::detail;
using circuit::contracts::DimensionId;
using circuit::contracts::Direction;
using circuit::test::require;

constexpr NetherOpening primary{{80, 72, 8}, Direction::east, 2, 3};
constexpr NetherOpening other{{10, 75, 1}, Direction::south, 5, 6};

CIRCUIT_TEST("portal points measure one uninterrupted rectangle through the selected cell") {
    std::map<BlockPos, BlockState> cells;
    auto read = [&cells](BlockPos p) { return cells.contains(p) ? cells.at(p) : blocks::air(); };
    for (auto gate : {primary, other}) {
        const auto along = gate.along;
        const auto state = nether_portal(along);
        for (int u = 0; u < gate.width; ++u)
            for (int v = 0; v < gate.height; ++v)
                cells[gate.origin.relative(along, u).relative(Direction::up, v)] = state;
        const auto last = gate.origin.relative(along, gate.width - 1).relative(Direction::up, gate.height - 1);
        cells[last.relative(along)] = state;
        cells[gate.origin.relative(Direction::down)] = nether_portal(along == Direction::east ? Direction::south : Direction::east);
        require(nether_opening(last, read) == gate, "do not join perpendicular planes or include a spur");
        require(nether_opening(gate.origin, read) == gate, "the selected side does not alter the origin");
        require(!nether_opening(last.relative(Direction::up), read), "air is not a point of interest");
    }
}

CIRCUIT_TEST("an arrival fits its ticket when the border lies at the end of the world") {
    using circuit::contracts::WorldBorder;
    for (const double side : {-1., 1.}) {
        WorldBorder border;
        border.x = border.z = side * WorldBorder::farthest;
        border.rest(1);
        for (const auto to : {DimensionId::overworld, DimensionId::the_nether}) {
            const PortalSearch search(to, {10, 70, 10}, edges(border, to));
            require(arrival_fits(search.target()), "the columns around the target exist");
        }
    }
}

CIRCUIT_TEST("portal lookup scales before flooring and compares all eligible cells in three dimensions") {
    PortalSearch into{DimensionId::the_nether, {-79.75, 72.999, -0.125}};
    require(into.target() == BlockPos{-10, 72, -1} && into.radius() == 16, "negative world coordinates floor");
    into.consider({7, 72, -1});
    require(!into.nearest(), "one beyond the narrow search square");
    into.consider({6, 72, 15});
    require(into.nearest() == BlockPos{6, 72, 15}, "inclusive corner, not a horizontal circle");
    for (const auto p : std::array{BlockPos{-9, 80, 0}, BlockPos{-8, 71, -1}, BlockPos{-9, 74, -1}})
        into.consider(p);
    require(into.nearest() == BlockPos{-8, 71, -1}, "a lower candidate breaks a squared-distance tie");
    PortalSearch back{DimensionId::overworld, {-9.75, 72., 0.125}};
    require(back.target() == BlockPos{-78, 72, 1} && back.radius() == 128, "fractional position precedes scaling");
    back.consider({-207, 72, 1});
    require(!back.nearest(), "one beyond the wide square");
    back.consider({50, 72, 1});
    require(back.nearest() == BlockPos{50, 72, 1}, "include the outermost column");
}

CIRCUIT_TEST("both Nether travel directions rotate only perpendicular planes and preserve the free depth") {
    Entity item{EntityKind::item};
    item.position = {80.5, 72.75, 8.5};
    item.velocity = {0.125, -0.25, 0.5};
    item.fall_distance = 0.25;
    item.item().rotation = {33.f, 14.f};
    nether_arrival(item, primary, other);
    require(std::abs(item.position.y - 76.56818181818181) < 1.e-12 &&
            std::abs(item.position.z - 2.142857142857143) < 1.e-12 && item.position.x == 10.5,
            "two by three to five by six with the item width removed");
    require(item.velocity == Vec3{-0.5, -0.25, 0.125} && item.item().rotation.yaw == 123.f &&
            item.item().rotation.pitch == 14.f && item.item().portal.cooldown == 300 && item.fall_distance == 0.25,
            "preserve pitch, vertical motion and fall progress");
    item.position = {10.375, 77.75, 3.5};
    nether_arrival(item, other, primary);
    require(item.position == Vec3{81., 73.31521739130434, 8.375} && item.item().rotation.yaw == 213.f,
            "the reverse perpendicular trip also adds a quarter turn");
    item.position = {81., 73.5, 9.1};
    nether_arrival(item, primary, other);
    require(item.position == Vec3{11.1, 78.13636363636364, 3.5}, "only the edge of the box touched the source");
    const auto before = item.velocity;
    item.position = {80., 72., 8.25};
    nether_arrival(item, primary, {{-80, 67, 40}, Direction::east, 4, 5});
    require(item.position == Vec3{-79.875, 67., 40.25} && item.velocity == before && item.item().rotation.yaw == 303.f,
            "parallel trip clamps the width fraction and keeps motion");
}
} // namespace
