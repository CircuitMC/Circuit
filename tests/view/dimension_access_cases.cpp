// SPDX-License-Identifier: AGPL-3.0-only
#include "dimension_fixture.hpp"

namespace circuit::test::avatar::worlds {
namespace {
// Use the real inbound packet decoder. Inspect the resulting admissions
// before advancing: these tests supply a view notification, not travel.
struct Inputs : Fixture {
    using Fixture::Fixture;
    void receive(Id id, Bytes packet) { h.network.receive(id, std::move(packet)); }
    void process() {
        sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
    }
    void change(Id id, DimensionId destination) {
        require(move(id, destination), "accepted camera change");
        flush();
        require(Probe::column(sessions, id, {destination, {}}), "column available at destination");
        clear();
    }
    void click(Id id, int y, int sequence) {
        receive(id, h.play("use_item_on").varint(0).position({0, y, 2}).varint(1).f32(.5f).f32(1).f32(.5f)
                       .boolean(false).boolean(false).varint(sequence).take());
    }
    void hit(Id id, Id other) {
        receive(id, h.play("interact").varint(sessions.find(other)->number).varint(1).boolean(false).take());
    }
};

CIRCUIT_TEST("admission checks the observed column and vertical limits in the sender's current world") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (auto destination : {nether, end}) {
        Inputs f(version);
        f.change(f.a, destination);
        f.click(f.a, -1, 1);
        f.click(f.a, 0, 2);
        f.click(f.b, -1, 1);
        f.receive(f.a, f.h.play("set_carried_item").i16(1).take());
        f.receive(f.b, f.h.play("set_carried_item").i16(2).take());
        f.process();
        const auto commands = f.h.queue.drain();
        require(commands.size() == 4, "only the lower face of the foreign world is out of bounds");
        const auto& one = contracts::get<PlayerUse>(commands[0].body);
        const auto& two = contracts::get<PlayerUse>(commands[1].body);
        require(commands[0].dimension == destination && one.player == player && one.pos == BlockPos{0, 0, 2} &&
                commands[1].dimension == level && two.player == f.sessions.find(f.b)->key() &&
                two.pos == BlockPos{0, -1, 2}, "same column, different lower bounds");
        require(commands[2].dimension == destination && contracts::get<PlayerResume>(commands[2].body).player == player &&
                commands[3].dimension == level && contracts::get<PlayerResume>(commands[3].body).player == two.player,
                "private slot selection follows the owner's avatar");
    }
}

CIRCUIT_TEST("a cached attack number is unusable across worlds and resolves again only after both arrive") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Inputs f(version);
        require(f.move(f.a, end), "first transfer");
        f.hit(f.a, f.b);
        f.hit(f.b, f.a);
        f.process();
        require(f.h.queue.drain().empty(), "old edges expire before the next tick");
        f.change(f.b, end);
        f.hit(f.a, f.b);
        f.hit(f.b, f.a);
        f.process();
        const auto commands = f.h.queue.drain();
        require(commands.size() == 2 && commands[0].dimension == end && commands[1].dimension == end,
                "both attacks belong to the shared destination");
        const auto& one = contracts::get<PlayerAttack>(commands[0].body);
        const auto& two = contracts::get<PlayerAttack>(commands[1].body);
        require(one.player == player && one.target == f.sessions.find(f.b)->key() && two.player == one.target &&
                two.target == player, "stable player identities after resubscription");
    }
}

CIRCUIT_TEST("a delayed survival dig cannot finish at matching coordinates in another world") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Inputs f(version);
        f.h.queue.admit(PlayerMode{player, 0}).value();
        for (auto dimension : {level, nether}) f.h.queue.admit(place({0, 0, 2}, blocks::stone()), dimension).value();
        f.tick();
        const auto dig = [&](int status) {
            f.receive(f.a, f.h.play("player_action").varint(status).position({0, 0, 2}).i8(1).varint(status + 1).take());
        };
        dig(0);
        dig(2);
        f.process();
        require(Probe::delayed(f.sessions, f.a) && f.h.queue.drain().empty(), "finish is pending in the source world");
        f.change(f.a, nether);
        dig(2);
        f.process();
        f.sessions.prepare_tick(*f.h.engine);
        require(!Probe::delayed(f.sessions, f.a), "do not retain the pending break");
        for (const auto& command : f.h.queue.drain())
            require(!contracts::holds_alternative<PlayerBreak>(command.body), "no replacement break at destination");
    }
}

CIRCUIT_TEST("spectator containers use local blocks and close without touching the next world's matching chest") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool stale_packet : {true, false}) {
        Inputs f(version);
        f.h.queue.admit(PlayerMode{player, 3}).value();
        const BlockPos at{0, 0, 2};
        f.h.queue.admit(place(at, blocks::stone())).value();
        for (auto dimension : {nether, end}) f.h.queue.admit(place(at, blocks::chest()), dimension).value();
        f.tick();
        f.clear();
        const std::vector kinds{f.h.packet("open_screen"), f.h.packet("container_close")};
        f.click(f.a, 0, 1);
        f.process();
        require(f.take(f.a, kinds).empty(), "source world has no chest here");
        f.change(f.a, nether);
        f.click(f.a, 0, 2);
        f.process();
        f.flush();
        const auto frames = f.take(f.a, kinds);
        require(frames.size() == 1 && protocol::open_packet(frames.front())->id == kinds.front(), "destination chest opens");
        require(f.move(f.a, end), "move with a window");
        if (stale_packet) {
            f.receive(f.a, f.h.play("container_close").varint(1).take());
            f.process();
        }
        f.flush();
        f.flush();
        require(f.take(f.a, kinds) == std::vector<Bytes>{f.h.wire.close_screen(1)} && f.take(f.b, kinds).empty(),
                "only the old window owner gets one close");
        require(f.h.queue.drain().empty(), "do not post a close to the unrelated chest");
    }
}
} // namespace
} // namespace circuit::test::avatar::worlds
