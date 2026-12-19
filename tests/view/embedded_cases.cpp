// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <stdexcept>

namespace circuit::test {
namespace {
CIRCUIT_TEST("an embedded arrow count follows health and can be cleared without changing the other fields") {
    for (const auto protocol : {769, 772}) {
        server::Wire wire(protocol);
        const auto code = protocol == 769 ? 0x5d : 0x5c;
        const auto expected = [&] { return protocol::Writer().varint(code).varint(2).u8(9).u8(3).f32(18); };
        server::Wire::PlayerData data{};
        data.health = 18;
        require(wire.player_data(2, data) == expected().u8(255).take(), "health without the optional entry");
        data.arrows = 1;
        require(wire.player_data(2, data) == expected().u8(12).u8(1).u8(1).u8(255).take(),
                "one embedded arrow on the first hit");
        data.health.reset();
        data.arrows = 0;
        data.absorption = 3;
        require(wire.player_data(2, data) == protocol::Writer().varint(code).varint(2)
                    .u8(12).u8(1).u8(0).u8(15).u8(3).f32(3).u8(255).take(), "clear before absorption");
        data.arrows = -1;
        bool rejected{};
        try { (void)wire.player_data(2, data); }
        catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "invalid counts are never sent");
    }
}
} // namespace
} // namespace circuit::test
