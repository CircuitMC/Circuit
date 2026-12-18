// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <initializer_list>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace circuit::test {
namespace {
using protocol::Uuid;

CIRCUIT_TEST("protocol 772 encodes coarse locator positions without coordinates from a finer scale") {
    constexpr Uuid player{7, 9};
    const server::Wire wire(772);
    const auto expected = [&](int operation, std::initializer_list<unsigned char> payload) {
        protocol::Writer packet;
        packet.u8(0x83).u8(1).u8(operation).u8(1).uuid(player).string("minecraft:default").u8(0);
        for (auto b : payload) packet.u8(b);
        return packet.take();
    };
    require(wire.chunk_waypoint(player, 3, 0, false) == expected(0, {2, 3, 0}) &&
            wire.chunk_waypoint(player, 4, 0, true) == expected(2, {2, 4, 0}), "column pair replaces all three block coordinates");
    require(wire.chunk_waypoint(player, -1, -2, true) ==
            expected(2, {2, 0xff, 0xff, 0xff, 0xff, 15, 0xfe, 0xff, 0xff, 0xff, 15}), "negative columns are signed VarInts");
    require(wire.azimuth_waypoint(player, -std::numbers::pi_v<float> / 2, false) ==
            expected(0, {3, 0xbf, 0xc9, 0x0f, 0xdb}), "east is a negative quarter turn in radians");
    require(wire.azimuth_waypoint(player, 2.03366375f, true) ==
            expected(2, {3, 0x40, 0x02, 0x27, 0x8c}), "an updated direction carries exactly one big-endian float");
    require(wire.untrack_player(player) == expected(1, {0}), "removal carries no position");
}

CIRCUIT_TEST("coarse locator encoding rejects protocol 769 and nonfinite bearings") {
    const server::Wire older(769), current(772);
    constexpr Uuid player{7, 9};
    const auto rejects = [](auto write) {
        try { (void)write(); }
        catch (const std::invalid_argument&) { return true; }
        return false;
    };
    for (bool update : {false, true}) {
        require(rejects([&] { return older.chunk_waypoint(player, 0, 0, update); }) &&
                rejects([&] { return older.azimuth_waypoint(player, 0, update); }), "no protocol 769 packet");
        constexpr auto infinity = std::numeric_limits<float>::infinity();
        for (auto angle : {infinity, -infinity, std::numeric_limits<float>::quiet_NaN()})
            require(rejects([&] { return current.azimuth_waypoint(player, angle, update); }), "bearing must be finite");
    }
}
} // namespace
} // namespace circuit::test
