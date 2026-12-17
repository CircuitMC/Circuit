// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <span>

namespace circuit::test {
namespace {
CIRCUIT_TEST("level events keep the supplied position and global flag for each receiver") {
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto packet = static_cast<std::uint8_t>(version == 769 ? 0x29 : 0x28);
        const auto check = [&](int event, protocol::WirePosition position, int data, bool global,
                               const std::array<std::uint8_t, 18>& observed) {
            const auto bytes = wire.level_event(event, position, data, global);
            require(std::ranges::equal(bytes, std::as_bytes(std::span{observed})), "complete level event packet");
            if (!global)
                require(wire.level_event(event, position, data) == bytes, "omitting global retains the local packet");
        };
        // Two receivers heard the same activation at different positions.
        check(1038, {-20, -60, -12}, 0, true, {packet, 0, 0, 4, 14, 0xff, 0xff, 0xfb, 0x3f, 0xff, 0xff, 0x4f, 0xc4,
                                               0, 0, 0, 0, 1});
        check(1038, {-20, -60, -44}, 0, true, {packet, 0, 0, 4, 14, 0xff, 0xff, 0xfb, 0x3f, 0xff, 0xfd, 0x4f, 0xc4,
                                               0, 0, 0, 0, 1});
        // The same event type was also observed with local delivery.
        check(1038, {-20, -60, 10}, 0, false, {packet, 0, 0, 4, 14, 0xff, 0xff, 0xfb, 0, 0, 0, 0xaf, 0xc4,
                                               0, 0, 0, 0, 0});
        check(1503, {-20, -60, -14}, 0, false, {packet, 0, 0, 5, 0xdf, 0xff, 0xff, 0xfb, 0x3f, 0xff, 0xff, 0x2f, 0xc4,
                                                0, 0, 0, 0, 0});
        if (version == 772)
            check(2001, {-20, -60, -12}, 85, false, {packet, 0, 0, 7, 0xd1, 0xff, 0xff, 0xfb, 0x3f, 0xff, 0xff, 0x4f,
                                                     0xc4, 0, 0, 0, 85, 0});
    }
}

CIRCUIT_TEST("appending global level events changes only their final flag and leaves later events local") {
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        constexpr protocol::WirePosition position{-33554432, -2048, 33554431};
        constexpr auto data = std::numeric_limits<std::int32_t>::min();
        auto local = wire.level_event(1038, position, data);
        auto global = local;
        require(local.size() == 18 && local.back() == std::byte{0}, "default local event");
        global.back() = std::byte{1};
        require(wire.level_event(1038, position, data, true) == global, "only the final flag changes");
        protocol::Writer out, expected;
        out.u8(42);
        wire.level_event(out, 1038, position, data);
        wire.level_event(out, 1038, position, data, true);
        wire.level_event(out, 1038, position, data, false);
        wire.level_event(out, 1038, position, data);
        expected.u8(42).raw(local).raw(global).raw(local).raw(local);
        require(out.bytes() == expected.bytes(), "the flag belongs only to its own packet");
    }
}
} // namespace
} // namespace circuit::test
