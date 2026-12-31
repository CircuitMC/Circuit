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

CIRCUIT_TEST("a spectator releases a clicked camera when the watched player disappears") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 1, true);
        h.join();
        const auto other = join_bob(h);
        h.tick();
        h.command("gamemode spectator Bob");
        h.tick();
        const auto target = h.sessions.find(h.id)->number;
        const auto self = h.sessions.find(other)->number;
        std::size_t read{};
        h.selected(other, read, {});
        h.network.receive(other, h.play("interact").varint(target).varint(1).boolean(false).take());
        h.tick();
        require(h.selected(other, read, {h.packet("set_camera")}) == std::vector<Bytes>{h.wire.set_camera(target)},
                "watch the clicked player");
        h.network.receive(other, h.play("accept_teleportation").varint(2).take());
        h.tick();
        h.command("tp 400 0 0");
        for (int i = 0; i < 6; ++i) h.tick();
        const auto frames = h.selected(other, read, {h.packet("set_camera"), h.packet("remove_entities")});
        require(frames == std::vector<Bytes>{h.wire.remove_entities({target}), h.wire.set_camera(self)},
                "restore the spectator's camera once on loss of the watched body");
        h.network.receive(other, h.play("accept_teleportation").varint(3).take());
        h.network.receive(other, h.play("move_player_pos").f64(1.5).f64(0).f64(.5).u8(1).take());
        h.tick();
        require(h.sessions.find(other)->position == Vec3{1.5, 0, .5}, "the spectator can move independently");
    }
}

CIRCUIT_TEST("view distance changes reconsider players in retained columns") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, {}, {}, [](auto& config) {
                   config.view_distance = 4;
                   config.tracking_distance = 128;
                   config.broadcast_range = 50;
                   config.spawn = [](const net::Identity& who) { return who.name == "Bob" ? Vec3{40.5, 0, .5} : spawn; };
               });
        h.join();
        const auto other = join_bob(h);
        const auto settings = [&](int radius) {
            return h.play("client_information").string("en_us").i8(static_cast<std::int8_t>(radius)).varint(0)
                .boolean(true).u8(127).varint(1).boolean(false).boolean(false).varint(0).take();
        };
        h.network.receive(other, settings(4));
        for (int i = 0; i < 4; ++i) h.tick();
        require(h.selected({h.packet("add_entity")}).empty(), "the viewer starts outside the scaled range");
        std::size_t read{};
        require(h.selected(other, read, {h.packet("add_entity")}).size() == 1, "the other player sees the viewer");
        const auto resize = [&](int radius) {
            h.input(settings(radius));
            h.tick();
            require(h.selected(other, read, {h.packet("entity_position_sync"), h.packet("rotate_head")}).empty(),
                    "resizing the camera does not move the viewer");
            return h.selected({h.packet("add_entity"), h.packet("remove_entities")});
        };
        const auto added = resize(4);
        const auto number = h.sessions.find(other)->number;
        require(added.size() == 1 && protocol::open_packet(added.front())->id == h.packet("add_entity") &&
                protocol::open_packet(added.front())->fields.varint() == number, "stationary subject becomes visible");
        require(resize(2) == std::vector<Bytes>{h.wire.remove_entities({number})}, "smaller radius retires the body");
    }
}
} // namespace
} // namespace circuit::test::avatar
