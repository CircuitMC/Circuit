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

CIRCUIT_TEST("chest close reconciles a contested shift-click against the player inventory") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        const auto other = join_bob(h);
        h.tick();
        constexpr BlockPos chest{1, 0, 2};
        h.tick({place(chest, blocks::chest()), insert(chest, 0, items::stone, 3)});
        for (auto id : {h.id, other})
            h.network.receive(id, h.play("use_item_on").varint(0).position({1, 0, 2}).varint(1).f32(.5f).f32(1).f32(.5f)
                                    .boolean(false).boolean(false).varint(1).take());
        h.tick();
        std::size_t read{};
        require(h.selected(other, read, {h.packet("open_screen")}).size() == 1, "second viewer opened the chest");
        auto click = h.play("container_click");
        click.varint(1).varint(1).i16(0).i8(0).varint(1).varint(2).i16(0).u8(0).i16(62);
        if (h.bundle.protocol == 769) click.varint(3).varint(h.item(items::stone));
        else click.boolean(true).varint(h.item(items::stone)).varint(3);
        const auto shift = click.varint(0).varint(0).u8(0).take();
        h.input(shift);
        h.network.receive(other, shift);
        h.network.receive(other, h.play("container_close").varint(1).take());
        h.tick();
        require(h.engine->player(player)->slots[44].count == 3 && h.engine->player(bob)->slots[44].empty(),
                "only the first shift-click took the stack");
        const auto frames = h.selected(other, read, {h.packet("container_set_content"), h.packet("container_set_slot")});
        require(frames == std::vector<Bytes>{h.wire.container_content(0, 2, std::vector<server::WireStack>(player_slots), {})} ||
                frames == std::vector<Bytes>{h.wire.container_slot(0, 2, 44, {})},
                "the losing client no longer sees its predicted stack in the last hotbar slot");
    }
}
} // namespace
} // namespace circuit::test::avatar
