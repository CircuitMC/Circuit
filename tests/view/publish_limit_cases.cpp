// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/limits.hpp"
#include "../support/engine_under_test.hpp"
#include <circuit/gameplay/rng.hpp>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

// What the rules and the clients produce may never end the world loop, neither
// before a tick, while the queue is full, nor after it, while packets are built.
namespace circuit::test {
namespace {
using namespace avatar;
constexpr const char* releases[]{"java-1.21.4", "java-1.21.8"};
constexpr std::size_t frame_limit = 2097151;

// A custom_data component of about `bytes` bytes that does not compress.
ComponentPatch bulky(std::int32_t protocol, std::size_t bytes, std::uint64_t seed) {
    const auto& codec = *protocol::ComponentCodec::for_protocol(protocol);
    gameplay::Rng random(seed);
    protocol::Writer w;
    const auto count = static_cast<std::int32_t>(bytes / 8);
    w.u8(10).u8(12).u16(1).u8('x').i32(count);
    for (std::int32_t i = 0; i < count; ++i) w.i64(static_cast<std::int64_t>(random.next()));
    w.u8(0);
    return ComponentPatch::make(protocol, {{codec.type_id("custom_data").value(), w.take()}}, {}, {});
}

int number_of(const Bytes& birth) { return protocol::open_packet(birth).value().fields.varint().value(); }

Bytes touch(const Host& h, int number) {
    return h.play("interact").varint(number).varint(0).varint(0).boolean(false).take();
}

SpawnResident seller(const std::vector<ComponentPatch>& goods) {
    SpawnResident worker;
    worker.no_ai = true;
    worker.position = {.5, 0., 2.5};
    worker.profile.data.job = Profession::cleric;
    for (const auto& patch : goods)
        worker.profile.offers.push_back({{items::emerald, 1}, {}, {items::bread, 1, 0, patch}, 0, 2, 1, 0, 0, 0.f, false});
    return worker;
}

CIRCUIT_TEST("the death screen waits for room in a full command queue and loses no tick") {
    using enum StatisticKind;
    for (auto version : releases) {
        Host h(version, portal_rules);
        h.join();
        h.tick();
        h.tick({PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}});
        require(h.engine->player(player)->avatar->living.dead, "the player waits on the death screen");
        const auto played = [&] { return h.engine->player(player)->statistics.get(custom, "minecraft:play_time"); };
        h.tick();
        const auto before = played();
        for (int i = 0; i < 3; ++i) {
            h.queue = CommandQueue(0, h.queue.next_admission());
            h.tick();
        }
        require(h.sessions.find(h.id) && !h.network.delivered(h.id).kicked, "the player stays connected");
        require(played() == before, "nothing was admitted");
        h.queue = CommandQueue(2, h.queue.next_admission());
        h.tick();
        require(played() == before + 2, "as many ticks as the queue has room for");
        h.queue = CommandQueue(65536, h.queue.next_admission());
        h.tick();
        require(played() == before + 5, "every tick is counted once");
        h.tick();
        require(played() == before + 6, "nothing is counted again");
        h.queue = CommandQueue(0, h.queue.next_admission());
        h.tick();
        h.queue = CommandQueue(65536, h.queue.next_admission());
        h.input(h.play("client_command").varint(0).take());
        for (int i = 0; i < 3; ++i) h.tick();
        require(!h.engine->player(player)->avatar->living.dead, "the player returns to life");
    }
}

CIRCUIT_TEST("a merchant with more component data than a frame holds still shows every trade") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({SetDifficulty{2}});
        h.tick();
        h.selected({});
        const auto small = bulky(h.bundle.protocol, 200, 9);
        std::vector<ComponentPatch> goods;
        for (std::uint64_t i = 1; i <= 4; ++i) goods.push_back(bulky(h.bundle.protocol, 900'000, i));
        goods.push_back(small);
        h.tick({seller(goods)});
        const auto births = h.selected({h.packet("add_entity")});
        require(births.size() == 1, "one seller in view");
        h.input(touch(h, number_of(births.front())));
        std::vector<Bytes> lists;
        for (int i = 0; i < 4; ++i) {
            h.tick();
            for (auto& list : h.selected({h.packet("merchant_offers")})) lists.push_back(std::move(list));
        }
        require(lists.size() == 1 && lists[0].size() < frame_limit, "one list within a frame");
        auto fields = protocol::open_packet(lists[0]).value().fields;
        require(fields.varint() == 1 && fields.varint() == 5, "all five trades");
        const auto kept = small.added()[0].value;
        require(!std::ranges::search(lists[0], kept).empty(), "a small component is still shown");
        require(h.sessions.find(h.id) && !h.network.delivered(h.id).kicked, "the player stays connected");
        require(h.engine->player(player)->merchant.read().open(), "the trade is open");
    }
}

CIRCUIT_TEST("a merchant's trades wait for a turn that has room for them") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({SetDifficulty{2}, SetPlayerSlot{player, 20, {items::stone, 1, 0, bulky(h.bundle.protocol, 700'000, 1)}}});
        h.tick();
        h.selected({});
        const auto offered = bulky(h.bundle.protocol, 700'000, 2);
        h.tick({seller({offered})});
        const auto births = h.selected({h.packet("add_entity")});
        require(births.size() == 1, "one seller in view");
        h.input(touch(h, number_of(births.front())));
        // The window's contents already hold the player's large stack.
        const std::vector<int> kinds{h.packet("open_screen"), h.packet("merchant_offers")};
        h.tick();
        require(h.selected(kinds).size() == 1, "the window opens, and its trades wait");
        std::vector<Bytes> list;
        for (int i = 0; i < 30 && list.empty(); ++i) {
            h.tick();
            list = h.selected(kinds);
        }
        require(list.size() == 1 && protocol::open_packet(list[0])->id == h.packet("merchant_offers") &&
                !std::ranges::search(list[0], offered.added()[0].value).empty(), "a later turn sends them complete");
        for (int i = 0; i < 3; ++i) h.tick();
        require(h.selected(kinds).empty(), "and only once");
    }
}

CIRCUIT_TEST("a stack whose raw damage contradicts its wear is shown bare") {
    for (auto version : releases) {
        Host h(version, portal_rules);
        const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        const auto id = h.item(items::flint_and_steel);
        const auto raw = [&](int value) {
            return ComponentPatch::make(h.bundle.protocol,
                                        {{codec.type_id("damage").value(), protocol::Writer{}.varint(value).take()}}, {}, {});
        };
        const server::WireStack sound{id, 1, 64, raw(70)}, wrong{id, 1, 63, raw(70)};
        require(view::observed_stack(sound) == sound, "wear beyond the limit is kept");
        const auto shown = view::observed_stack(wrong);
        require(shown == server::WireStack{id, 1, 0, {}}, "the contradiction is dropped");
        require(h.wire.container_slot(0, 1, 36, shown) == h.wire.container_slot(0, 1, 36, {id, 1}), "and can be written");
    }
}

CIRCUIT_TEST("an entity name that no client can decode is left out of its metadata") {
    for (auto version : releases) {
        Host h(version, portal_rules);
        const auto& codec = *protocol::ComponentCodec::for_protocol(h.bundle.protocol);
        const auto broken = ComponentPatch::make(h.bundle.protocol,
            {{codec.type_id("custom_name").value(), protocol::Writer{}.u8(99).take()}}, {}, {});
        const ComponentPatch clear;
        require(!gameplay::AnimalName::valid_text(broken), "not a text");
        require(h.wire.player_data(7, {}, &broken) == h.wire.player_data(7, {}, &clear), "shown without a name");
    }
}

CIRCUIT_TEST("impossible jump charges are ignored and unknown command block modes end the connection") {
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 1);
        h.join();
        h.tick();
        const auto jump = h.bundle.protocol == 769 ? 5 : 3;
        for (int charge : {101, -1, INT32_MAX, INT32_MIN})
            h.input(h.play("player_command").varint(1).varint(jump).varint(charge).take());
        h.input(h.play("set_command_block").position({1, 0, 0}).string("say a", 32767).varint(0).u8(255).take());
        h.tick();
        require(h.sessions.find(h.id) && !h.network.delivered(h.id).kicked, "the player stays connected");
        h.move(0.7);
        h.tick();
        require(h.engine->player(player)->avatar->position.x == 0.7, "later input is still read");
        // As recorded for mode 9 (join/inputs).
        for (int mode : {-1, 3, INT32_MAX}) {
            Host other(version, portal_rules, nullptr, 1);
            other.join();
            other.tick();
            other.input(other.play("set_command_block").position({1, 0, 0}).string("say a", 32767).varint(mode).u8(0).take());
            other.tick();
            require(other.network.delivered(other.id).kicked.has_value(), "a mode that cannot be read");
        }
    }
}

CIRCUIT_TEST("item use, trades, signs, command blocks and vehicles survive extreme values") {
    constexpr float nan = std::numeric_limits<float>::quiet_NaN(), infinite = std::numeric_limits<float>::infinity();
    constexpr double far = std::numeric_limits<double>::max(), none = std::numeric_limits<double>::quiet_NaN();
    for (auto version : releases) {
        Host h(version, portal_rules, nullptr, 0, true, {}, false, 2, false, engine_under_test());
        h.join();
        h.tick({SetDifficulty{2}});
        h.tick();
        h.selected({});
        const auto alive = [&](std::string_view after) {
            h.tick();
            require(h.sessions.find(h.id) && !h.network.delivered(h.id).kicked, after);
        };
        const std::uint16_t thrown[]{items::snowball, items::trident, items::crossbow, items::bow,
                                     items::fishing_rod, items::ender_pearl, items::wind_charge, items::egg,
                                     items::splash_potion, items::firework_rocket, items::brush};
        for (const auto kind : thrown) for (const auto yaw : {nan, infinite, -infinite, 3.4e38f, -1e20f, 1e-40f}) {
            h.tick({SetPlayerSlot{player, 36, {kind, 1}}});
            h.input(h.play("use_item").varint(0).varint(1).f32(yaw).f32(-yaw).take());
            h.input(h.play("player_action").varint(5).position({0, 0, 0}).u8(0).varint(0).take());
            alive(items::info(kind)->name);
        }
        h.tick({seller({ComponentPatch{}})});
        const auto births = h.selected({h.packet("add_entity")});
        require(!births.empty(), "a seller in view");
        h.input(touch(h, number_of(births.back())));
        alive("opening a trade");
        for (int index : {-1, 1, 255, 256, INT32_MAX, INT32_MIN}) {
            h.input(h.play("select_trade").varint(index).take());
            alive("a trade that is not offered");
        }
        for (int button : {-128, -1, 2, 40, 99, 127}) for (int slot : {-32768, -999, -1, 2, 39, 32767})
            for (int mode : {0, 1, 2, 3, 4, 5, 6}) {
                h.input(h.play("container_click").varint(1).varint(0).i16(static_cast<std::int16_t>(slot))
                            .i8(static_cast<std::int8_t>(button)).varint(mode).varint(0).varint(0).take());
                h.sessions.process(h.network, h.out, *h.engine);
            }
        alive("impossible clicks in a trade");
        h.input(h.play("container_close").varint(1).take());
        constexpr std::array<std::array<int, 3>, 3> places{{{1, 0, 0}, {33554431, 2047, 33554431}, {-33554432, -2048, -33554432}}};
        for (const auto& [x, y, z] : places) {
            auto sign = h.play("sign_update");
            sign.position({x, y, z}).boolean(true);
            for (int i = 0; i < 4; ++i) sign.string(std::string(384, 'w'), 384);
            h.input(sign.take());
            h.input(h.play("set_command_block").position({x, y, z}).string(std::string(32767, 'w'), 32767).varint(2).u8(7).take());
            h.input(h.play("set_command_minecart").varint(INT32_MAX).string("say a", 32767).boolean(true).take());
            alive("edits far from anything");
        }
        for (const auto value : {none, far, -far, 3.0e7, 1e-300}) {
            h.input(h.play("move_vehicle").f64(value).f64(value).f64(value).f32(nan).f32(infinite).boolean(true).take());
            h.input(h.play("paddle_boat").boolean(true).boolean(true).take());
        }
        h.tick();
        require(h.engine->player(player).has_value(), "the world goes on");
    }
}
} // namespace
} // namespace circuit::test
