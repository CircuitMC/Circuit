// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <span>

namespace circuit::test {
namespace {
CIRCUIT_TEST("a landing emits a local block particle with the support state and an explicit count") {
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto id = static_cast<std::uint8_t>(version == 769 ? 42 : 41);
        const auto count = static_cast<std::uint8_t>(version == 769 ? 140 : 130);
        // The same drop over stone at x=2.5 y=-60 z=25.5. The caller
        // supplies the count; the block particle uses an extra state ID.
        const std::array<std::uint8_t, 49> expected{
            id, 0, 0, 0x40, 4, 0, 0, 0, 0, 0, 0, 0xc0, 0x4e, 0, 0, 0, 0, 0, 0,
            0x40, 0x39, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
            0x3e, 0x19, 0x99, 0x9a, 0, 0, 0, count, 1, 1
        };
        const auto particle = wire.landing_particles({2.5, -60, 25.5}, 1, count);
        require(std::ranges::equal(particle, std::as_bytes(std::span{expected})), "observed bytes for this release");
        const auto wider = wire.landing_particles({-1.5, 0, 5.5}, 2048, 40);
        require(wider.size() == 50 && wider[47] == std::byte{1} &&
                wider[48] == std::byte{128} && wider[49] == std::byte{16}, "state uses a separate VarInt");
        const auto rejects = [&](double y, int state, int amount) {
            try { (void)wire.landing_particles({0, y, 0}, state, amount); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        require(rejects(0, -1, count) && rejects(0, 1, 0) && rejects(0, 1, -1) &&
                rejects(std::numeric_limits<double>::infinity(), 1, count), "reject invalid particle arguments");
    }
}
} // namespace
} // namespace circuit::test
