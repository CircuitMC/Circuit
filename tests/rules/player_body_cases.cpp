// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/player.hpp>

namespace {
using namespace circuit;
using circuit::test::require;

CIRCUIT_TEST("player collision boxes share the feet position across standing crouching and crawling poses") {
    using namespace gameplay::player;
    constexpr contracts::Vec3 feet{-1.5, -4.0, 7.25};
    const auto standing = body(feet);
    const auto crouching = body(feet, Pose{0, true}.id());
    const auto crawling = body(feet, Pose{3, true}.id());
    for (const auto box : {standing, crouching, crawling}) {
        require(box.min_x == feet.x - 0.3 && box.max_x == feet.x + 0.3 && box.min_z == feet.z - 0.3 &&
                box.max_z == feet.z + 0.3 && box.min_y == feet.y, "shared base");
    }
    require(standing.max_y == feet.y + 1.8 && crouching.max_y == feet.y + 1.5 &&
            crawling.max_y == feet.y + 0.6, "the forced pose takes precedence over the key");
    const gameplay::physics::Aabb above{feet.x, crouching.max_y, feet.z, feet.x + 1, feet.y + 3, feet.z + 1};
    require(standing.intersects(above) && !crouching.intersects(above) && !crawling.intersects(above),
            "faces that only touch do not overlap");
}
} // namespace
