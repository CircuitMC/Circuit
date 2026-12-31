// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/access.hpp"
#include "avatar_fixture.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/protocol/nbt.hpp>
#include <limits>

// What one connection may ask for in a short time.
namespace circuit::test::avatar {
namespace {
constexpr const char* versions[]{"java-1.21.4", "java-1.21.8"};

Bytes line(const Host& h, std::string_view text) {
    auto w = h.play("chat");
    w.string(text).i64(1).i64(88).boolean(false).varint(0).u8(0).u8(0).u8(0);
    if (h.bundle.protocol == 772) w.u8(1);
    return w.take();
}

struct Room {
    std::shared_ptr<server::access::Book> book = std::make_shared<server::access::Book>();
    Host h;
    net::ConnId bob{};
    std::size_t read{};

    explicit Room(const char* version)
        : h(version, player_rules, nullptr, 0, false, {}, false, 2, false, runtime::server_engine_factory(),
            std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, book) {
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{2, 4}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.selected(bob, read, {});
    }
    void burst(int messages) { while (messages--) h.input(line(h, "again")); }
    void wait(int ticks) { while (ticks--) h.tick(); }
    bool here() { return h.sessions.find(h.id) != nullptr; }
    std::string reason() { return h.network.delivered(h.id).kicked.value_or("none"); }
    std::size_t heard() { return h.selected(bob, read, {h.packet("player_chat")}).size(); }
};

// The sums and the reason were recorded on the official servers of both
// releases: 20 for each message or command, 1 less each tick, the end at 200.
CIRCUIT_TEST("ten messages at once end the connection of their sender only") {
    for (auto version : versions) {
        Room nine(version);
        nine.burst(9);
        nine.wait(1);
        require(nine.here() && nine.heard() == 9, "nine are fine");
        Room ten(version);
        ten.burst(10);
        ten.wait(1);
        require(!ten.here() && ten.reason() == "translate:disconnect.spam", "the tenth ends it, not " + ten.reason());
        require(ten.heard() == 10, "the last message was still sent");
        require(ten.h.sessions.find(ten.bob), "the listener stays");
    }
}

CIRCUIT_TEST("chat and commands share one count that falls with the ticks") {
    for (auto version : versions) {
        for (const bool enough : {false, true}) {
            // 180 less the ticks, and 40 more: 20 ticks are too few.
            Room room(version);
            room.burst(9);
            room.wait(enough ? 21 : 20);
            room.burst(2);
            room.wait(1);
            require(room.here() == enough, "two more after " + std::to_string(enough ? 21 : 20) + " ticks");
        }
        Room mixed(version);
        mixed.burst(5);
        for (int i = 0; i < 5; ++i) mixed.h.command(i % 2 ? "no such command" : "list");
        mixed.wait(1);
        require(!mixed.here() && mixed.reason() == "translate:disconnect.spam", "commands count too");
    }
}

CIRCUIT_TEST("operators are never sent away for chat but keep their count") {
    for (auto version : versions) {
        Room room(version);
        room.h.sessions.console_admin("whitelist add Alice", room.h.out); // The list is enforced here.
        room.h.sessions.console_admin("op Alice", room.h.out);
        room.burst(60);
        room.wait(1);
        require(room.here(), "an operator stays");
        room.h.sessions.console_admin("deop Alice", room.h.out);
        room.wait(1);
        require(room.here(), "silence is no spam: " + room.reason());
        room.burst(1);
        room.wait(1);
        require(!room.here(), "the next message is one too many");
    }
}

// Only 1.21.4 sends whole stacks with a click.
CIRCUIT_TEST("predicted stacks of clicks that wait for a tick stay within the shared limit") {
    Host h("java-1.21.4", portal_rules);
    h.join();
    h.tick();
    const auto type = protocol::ComponentCodec::for_protocol(769)->type_id("minecraft:custom_data").value();
    auto data = protocol::nbt::Tag::compound();
    data.set("a", protocol::nbt::Tag::byte_array(std::vector<std::int8_t>(900'000, 7)));
    protocol::Writer value;
    protocol::nbt::write_network(value, data);
    const auto bytes = value.take();
    const auto admitted = h.queue.next_admission();
    const auto content = h.packet("container_set_content");
    h.selected({});
    for (int i = 0; i < 60; ++i) {
        auto w = h.play("container_click").varint(0).varint(0).i16(36).i8(0).varint(0).varint(1).i16(36);
        w.varint(1).varint(h.item(items::stone)).varint(1).varint(0).varint(type).raw(bytes).varint(0);
        h.input(w.take());
        h.sessions.process(h.network, h.out, *h.engine);
        h.sessions.publish(*h.engine, h.out); // a turn of a frozen world
        h.out.flush();
    }
    const auto kept = h.queue.next_admission() - admitted;
    require(kept > 10 && kept * bytes.size() <= (24u << 20), "clicks kept: " + std::to_string(kept));
    h.tick();
    require(h.sessions.find(h.id) != nullptr && !h.selected({content}).empty(), "the window is corrected");
}

// A freeze can commit prefixes for as long as it lasts, and all of them share
// one log record with the tick that ends it.
CIRCUIT_TEST("texts for signs and command blocks that wait for a tick stay within the shared limit") {
    for (auto version : versions) for (const bool sign : {true, false}) {
        Host h(version, portal_rules, nullptr, 1, true, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, {}, {},
               [](view::Sessions::Config& c) { c.command_blocks = true; });
        h.join();
        h.tick();
        std::string wide;
        for (int i = 0; i < 384; ++i) wide += "\xe4\xb8\x96";
        auto w = h.play(sign ? "sign_update" : "set_command_block");
        w.position({1, 0, 1});
        if (sign) {
            w.boolean(true);
            for (int i = 0; i < 4; ++i) w.string(wide, 384);
        } else w.string(std::string(32'000, 'w'), 32'767).varint(2).u8(0);
        const auto bytes = w.take();
        TickInput waiting{1, {}};
        const auto prefix = [&] {
            for (auto& c : h.queue.drain()) waiting.commands.push_back(std::move(c));
        };
        const std::size_t rounds = (70u << 20) / bytes.size() / 50;
        for (std::size_t i = 0; i < rounds; ++i) {
            for (int n = 0; n < 50; ++n) h.input(bytes);
            h.sessions.process(h.network, h.out, *h.engine);
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            prefix();
        }
        const auto kept = waiting.commands.size();
        require(kept > 500 && encode_tick_input(waiting).size() <= (40u << 20), "edits kept: " + std::to_string(kept));
        h.tick();
        h.input(bytes);
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.size() == 1, "the next tick has room again");
    }
}

// Only the tick that ends a freeze makes room again. Its input must arrive.
CIRCUIT_TEST("a world that is full while its clock stands still serves operators, keepalives and logins") {
    for (auto version : versions) {
        std::vector<std::string> controls;
        const auto book = std::make_shared<server::access::Book>();
        Host h(version, portal_rules, nullptr, 0, false, {}, false, 3, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, book, {},
               [&](view::Sessions::Config& c) {
                   c.control_request = [&](net::ConnId, std::string_view line) { controls.emplace_back(line); return true; };
               });
        h.sessions.console_admin("whitelist add Alice", h.out);
        h.sessions.console_admin("op Alice", h.out);
        h.join();
        h.tick();
        const auto corrections = h.packet("player_position");
        h.selected({});
        const auto turn = [&] {
            h.sessions.process(h.network, h.out, *h.engine);
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
        };
        h.sessions.strain(true);
        h.move(1);
        h.command("setblock 1 1 1 stone");
        h.command("tick unfreeze");
        turn();
        require(controls == std::vector<std::string>{"tick unfreeze"}, "the clock can be started");
        require(!h.queue.size() && h.sessions.find(h.id), "nothing else is admitted");
        h.sessions.strain(false);
        h.tick();
        require(!h.selected({corrections}).empty(), "the client returns to where the world has it");
        h.move(1);
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.size() || h.sessions.find(h.id)->position.x == 1, "input counts again");
    }
}

CIRCUIT_TEST("players who leave a world without room follow in later ticks") {
    for (auto version : versions) {
        Host h(version, portal_rules);
        h.join();
        const auto other = h.network.connect(h.bundle.protocol);
        h.network.admit({other, {protocol::Uuid{2, 4}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        h.tick();
        require(h.engine->dump().tickets.size() == 4, "two tickets for each");
        h.queue = CommandQueue(6, h.queue.next_admission());
        h.network.leave(h.id);
        h.network.leave(other->id());
        h.sessions.process(h.network, h.out, *h.engine);
        require(!h.sessions.size() && h.sessions.departures_wait(), "one of them finds no room");
        h.tick();
        require(h.engine->dump().tickets.size() == 2 && h.sessions.departures_wait() == false, "the queue has the other one");
        h.tick();
        require(h.engine->dump().tickets.empty(), "both have left");
    }
}
} // namespace
} // namespace circuit::test::avatar
