// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/gameplay/entity_bearing.hpp"

namespace {
CIRCUIT_TEST("arrow heading agrees with measured rotations at release on both protocols") {
    using circuit::gameplay::detail::arrow_angle;
    const auto check = [](double x, double y, double z, float yaw, float pitch) {
        circuit::test::require(arrow_angle(z, x) == yaw && arrow_angle(std::hypot(x, z), y) == pitch,
                               "initial yaw and pitch before drag");
    };
    check(-0.024260848208130802, 0.04774845881817599, 2.9607916535684042, -0.46945304f, 0.9238667f);
    check(0.018125592228130625, 0.008396213408760931, 3.0191626900583017, 0.34410027f, 0.15941459f);
}
} // namespace
