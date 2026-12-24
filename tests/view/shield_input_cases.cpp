// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {

std::vector<PlayerShield> guards(Host& h) {
    h.sessions.process(h.network, h.out, *h.engine);
    h.sessions.prepare_tick(*h.engine);
    auto input = h.queue.drain();
    std::vector<PlayerShield> result;
    for (const auto& command : input) {
        if (const auto* guard = contracts::get_if<PlayerShield>(&command.body)) {
            require(command.dimension == level, "guard follows the player dimension");
            result.push_back(*guard);
        }
    }
    h.engine->advance(std::move(input));
    h.sessions.publish(*h.engine, h.out);
    h.out.flush();
    return result;
}

ItemStack shield() { return {items::by_name("minecraft:shield").value(), 1}; }

CIRCUIT_TEST("a raised shield contributes one current hand per player tick starting with the fifth") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) for (int hand : {0, 1}) {
            Host h(version, rules);
            h.join();
            const std::uint8_t slot = hand ? offhand_slot : hotbar_first + 8;
            h.tick({SetPlayerSlot{player, slot, shield()}});
            if (!hand) h.input(h.play("set_carried_item").i16(8).take());
            h.input(h.play("use_item").varint(hand).varint(1).f32(0).f32(0).take());
            for (int i = 0; i < 4; ++i) {
                h.sessions.process(h.network, h.out, *h.engine);
                require(guards(h).empty(), "input batches cannot advance the raise delay");
            }
            const auto active = rules == portal_rules ? std::vector{PlayerShield{player, slot}} : std::vector<PlayerShield>{};
            require(guards(h) == active, "only the new rules submit a guard on the fifth tick");
            h.input(h.play("use_item").varint(hand).varint(2).f32(0).f32(0).take());
            require(guards(h) == active, "a repeated use neither restarts the delay nor duplicates the guard");
            require(guards(h) == active, "holding renews the guard");
            h.input(h.play("player_action").varint(5).position({0, 0, 0}).i8(0).varint(3).take());
            require(guards(h).empty() && guards(h).empty(), "release needs no further command");
        }
    }
}

CIRCUIT_TEST("shield guard renewals stop when the selected item changes or the player leaves") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        h.join();
        h.tick({SetPlayerSlot{player, hotbar_first, shield()}, SetPlayerSlot{player, offhand_slot, shield()}});
        h.input(h.play("use_item").varint(0).varint(1).f32(0).f32(0).take());
        for (int i = 0; i < 4; ++i) h.tick();
        h.input(h.play("set_carried_item").i16(1).take());
        require(guards(h).empty(), "the old main hand is no longer selected");
        h.input(h.play("use_item").varint(1).varint(2).f32(0).f32(0).take());
        for (int i = 0; i < 4; ++i) h.tick();
        h.input(h.play("set_carried_item").i16(0).take());
        require(guards(h) == std::vector{PlayerShield{player, offhand_slot}}, "changing the hotbar leaves the offhand active");
        h.network.leave(h.id);
        require(guards(h).empty(), "no guard after disconnect");
        h.join();
        require(guards(h).empty(), "no guard on a fresh connection");
    }
}

CIRCUIT_TEST("an axe disables shield renewals without changing the older release and cooldown feedback") {
    constexpr PlayerKey other{2, 9};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            Host h(version, rules);
            h.join();
            auto peer = h.network.connect(h.bundle.protocol);
            const auto observer = peer->id();
            h.network.admit({peer, {protocol::Uuid{other.hi, other.lo}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.network.receive(observer, h.play("accept_teleportation").varint(1).take());
            h.tick({SetPlayerSlot{player, 36, {items::by_name("minecraft:iron_axe").value(), 1}},
                    SetPlayerSlot{other, 45, shield()}});
            h.network.receive(observer, h.play("move_player_pos_rot").f64(2.5).f64(0).f64(0.5).f32(90).f32(0).u8(1).take());
            for (int i = 0; i < 24; ++i) h.tick();
            const auto raise = [&] {
                h.network.receive(observer, h.play("use_item").varint(1).varint(1).f32(0).f32(0).take());
            };
            raise();
            for (int i = 0; i < 5; ++i) h.tick();
            const auto watch = std::vector{h.packet("cooldown"), h.packet("set_entity_data")};
            std::size_t offset{};
            h.selected(observer, offset, watch);
            h.input(h.play("interact").varint(2).varint(1).boolean(false).take());
            h.tick();
            server::Wire::PlayerData lowered{};
            lowered.living = 2;
            const auto feedback = h.selected(observer, offset, watch);
            require(std::ranges::count(feedback, h.wire.cooldown("minecraft:shield", 100)) == 1 &&
                    std::ranges::count(feedback, h.wire.player_data(2, lowered)) == 1, "one disable and one lowered offhand");
            raise();
            for (int i = 0; i < 6; ++i) require(guards(h).empty(), "no block during cooldown");
        }
    }
}

} // namespace
} // namespace circuit::test::avatar
