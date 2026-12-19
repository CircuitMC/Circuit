// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <array>

namespace circuit::test {
namespace {
CIRCUIT_TEST("tracked effect lists retain their packet index, colors and explicit empty representation") {
    for (int protocol : {769, 772}) {
        const server::Wire wire(protocol, {});
        using gameplay::effects::Particle;
        const std::array effects{Particle{"entity_effect", 0xff87a363}, Particle{"item_slime", 0}};
        protocol::Writer actual, expected;
        wire.write_particles(actual, effects);
        expected.u8(10).varint(18).varint(2).varint(20).u8(255).u8(135).u8(163).u8(99)
                .varint(protocol == 769 ? 48 : 49);
        require(actual.bytes() == expected.bytes(), "poison color and a protocol-specific particle");
        wire.write_particles(actual, {});
        expected.u8(10).varint(18).varint(0);
        require(actual.bytes() == expected.bytes(), "clear is an explicit empty list");
        server::Wire::PlayerData data{};
        data.particles.emplace(effects.begin(), effects.end());
        const auto frame = wire.player_data(11, data);
        protocol::Writer player;
        player.varint(protocol == 769 ? 0x5d : 0x5c).varint(11).u8(10).varint(18).varint(2)
              .varint(20).u8(255).u8(135).u8(163).u8(99).varint(protocol == 769 ? 48 : 49).u8(255);
        require(frame == player.bytes(), "the existing player encoding is unchanged");
    }
}
} // namespace
} // namespace circuit::test
