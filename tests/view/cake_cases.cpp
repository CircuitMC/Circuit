// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/contracts/cake_use.hpp>
#include <algorithm>

namespace circuit::test::avatar {
namespace {
constexpr BlockPos dessert{0, 0, 2};

struct Guests : Host {
    net::ConnId witness;
    std::size_t offset{};
    int serial{};

    explicit Guests(const char* version, int mode = 0)
        : Host(version, portal_rules, nullptr, mode, false, {}, false, 2, false, engine_under_test()) {
        join();
        const auto peer = network.connect(bundle.protocol);
        witness = peer->id();
        network.admit({peer, {protocol::Uuid{8, 7}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(witness, play("accept_teleportation").varint(1).take());
        tick();
    }
    BlockState cake(std::string_view name, bool lit = false) const {
        const auto type = registry::find_block(bundle.schema.content_release, name).value();
        if (!lit) return BlockState::registered(registry::block(type).default_state);
        const std::array fields{registry::Property{"lit", "true"}};
        return BlockState::registered(*registry::state_of(type, fields));
    }
    void setup(BlockState target, ItemStack held = {}, ItemStack other = {}) {
        tick({place(dessert, target), SetPlayerSlot{player, hotbar_first, held}, SetPlayerSlot{player, offhand_slot, other}});
        selected({});
        selected(witness, offset, {});
    }
    void click(float height, bool off = false) {
        input(play("use_item_on").varint(off).position({dessert.x, dessert.y, dessert.z}).varint(1)
              .f32(.5f).f32(height).f32(.5f).boolean(false).boolean(false).varint(++serial).take());
    }
    void check(const Bytes& packet, CakeUse action, BlockPos at = dessert) const {
        const auto expected = wire.cake_sound(action, at, 0);
        require(packet.size() == expected.size() && std::ranges::equal(std::span(packet).first(packet.size() - 8),
                std::span(expected).first(expected.size() - 8)), "one matching sound with a session seed");
    }
};

CIRCUIT_TEST("cake sounds use the observed holders, center coordinates and placement pitch") {
    using enum CakeUse;
    for (const auto protocol : {769, 772}) {
        server::Wire wire(protocol);
        const auto id = wire.ids().id(circuit::protocol::State::play, circuit::protocol::Bound::clientbound, "sound");
        const auto verify = [&](CakeUse action, int holder, float pitch) {
            const auto expected = circuit::protocol::Writer{}.varint(id).varint(holder).varint(4)
                .i32(4).i32(-476).i32(20).f32(1).f32(pitch).i64(37).take();
            require(wire.cake_sound(action, {0, -60, 2}, 37) == expected, "signed block center and block category");
        };
        verify(place_cake, protocol == 769 ? 1618 : 1694, .8f);
        verify(place_candle, protocol == 769 ? 251 : 253, .8f);
        verify(add_candle, protocol == 769 ? 228 : 230, 1);
        verify(extinguish, protocol == 769 ? 248 : 250, 1);
    }
}

CIRCUIT_TEST("cake placement excludes the actor but installing and extinguishing a candle reaches both players") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Guests h(version);
        const std::vector sound{h.packet("sound")};
        const std::vector reply{h.packet("sound"), h.packet("block_update"), h.packet("block_changed_ack")};
        for (auto item : {items::cake, items::blue_candle}) {
            h.tick({place(dessert.relative(Direction::up), blocks::air())});
            h.setup(blocks::stone(), {item, 1});
            h.click(1);
            h.tick();
            const auto others = h.selected(h.witness, h.offset, sound);
            require(others.size() == 1 && h.selected(sound).empty(), "only the witness hears a placed block");
            h.check(others.front(), item == items::cake ? CakeUse::place_cake : CakeUse::place_candle,
                    dessert.relative(Direction::up));
        }
        h.tick({place(dessert.relative(Direction::up), blocks::air())});
        h.setup(h.cake("cake"), {}, {items::red_candle, 2});
        h.click(.5f, true);
        h.tick();
        const auto first = h.selected(reply);
        require(!first.empty() && first.back() == h.wire.block_changed_ack(h.serial) &&
                h.engine->player(player)->slots[offhand_slot].count == 1, "one offhand candle added");
        h.check(first.front(), CakeUse::add_candle);
        require(h.selected(h.witness, h.offset, sound) == std::vector<Bytes>{first.front()}, "same sound for a nearby player");
        h.setup(h.cake("red_candle_cake", true));
        h.click(.5f);
        h.tick();
        require(h.selected(sound).empty() && h.selected(h.witness, h.offset, sound).empty(), "full hunger at the lower face");
        h.click(.50001f);
        h.tick();
        const auto second = h.selected(reply);
        require(!second.empty() && second.back() == h.wire.block_changed_ack(h.serial), "flame correction acknowledged");
        h.check(second.front(), CakeUse::extinguish);
        require(h.selected(h.witness, h.offset, sound) == std::vector<Bytes>{second.front()}, "both hear the flame");
    }
}

CIRCUIT_TEST("cake bites release one colored candle before the block reply without a meal sound") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Guests h(version, 1);
        h.setup(h.cake("blue_candle_cake", true));
        h.click(.5f);
        h.tick();
        const std::vector types{h.packet("add_entity"), h.packet("block_update"), h.packet("sound")};
        const auto type = [](const Bytes& frame) { return protocol::open_packet(frame)->id; };
        for (auto frames : {h.selected(types), h.selected(h.witness, h.offset, types)}) {
            require(!frames.empty() && type(frames.front()) == h.packet("add_entity") &&
                    std::ranges::count(frames, h.packet("add_entity"), type) == 1 &&
                    std::ranges::count(frames, h.packet("sound"), type) == 0, "candle appears once before the correction");
        }
        const auto item = h.engine->appearance(level, {1}).value();
        require(item.item().stack == ItemStack{items::blue_candle, 1} && item.item().pickup_delay == 10,
                "a matching candle on the creative bite");
    }
}
} // namespace
} // namespace circuit::test::avatar
