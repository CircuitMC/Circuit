// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
constexpr PlayerKey bob{2, 9};

net::ConnId join_bob(Host& h) {
    const auto peer = h.network.connect(h.bundle.protocol);
    h.network.admit({peer, {protocol::Uuid{bob.hi, bob.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
    h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
    return peer->id();
}

CIRCUIT_TEST("item pickup passes a full survival inventory to the next eligible viewer") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        join_bob(h);
        h.tick();
        std::vector<CommandBody> setup;
        for (std::uint8_t slot = 9; slot < offhand_slot; ++slot)
            setup.push_back(SetPlayerSlot{player, slot, {items::stone, 64}});
        setup.push_back(SpawnItem{{0.5, 0.2, 0.5}, {}, {items::stone, 3}});
        h.tick(std::move(setup));
        h.tick();
        require(h.engine->player(player)->slots[36].count == 64 &&
                h.engine->player(bob)->slots[36] == ItemStack{items::stone, 3} && !h.engine->entity(level, {1}),
                "the second player takes the drop while both stand still");
    }
}
} // namespace
} // namespace circuit::test::avatar
