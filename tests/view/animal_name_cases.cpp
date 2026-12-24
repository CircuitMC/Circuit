// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("animal names use optional component 2 and an independent visible flag 3 on both releases") {
    for (int protocol : {769, 772}) {
        server::Wire wire(protocol);
        const auto name = named(items::name_tag, 1, "Roxy", 0, protocol).components;
        const auto actual = wire.player_data(7, {}, &name);
        const auto expected = protocol::Writer{}.varint(protocol == 769 ? 0x5d : 0x5c).varint(7)
            .u8(2).varint(6).boolean(true).u8(8).u16(4).raw(protocol::as_bytes("Roxy")).u8(0xff).take();
        require(actual == expected, "packet bytes for the first use on a cow");
        const ComponentPatch clear;
        server::Wire::PlayerData data{};
        data.flags = 1;
        data.health = 8;
        require(wire.player_data(7, data, &clear, false) ==
                protocol::Writer{}.varint(protocol == 769 ? 0x5d : 0x5c).varint(7).u8(0).varint(0).u8(1)
                    .u8(2).varint(6).boolean(false).u8(3).varint(8).boolean(false).u8(9).varint(3).f32(8).u8(0xff).take(),
                "clear fields remain ordered between flags and health");
        bool refused{};
        try { (void)server::Wire(protocol == 769 ? 772 : 769).player_data(7, {}, &name); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a name from the other release cannot be projected");
    }
}
} // namespace
} // namespace circuit::test::avatar
