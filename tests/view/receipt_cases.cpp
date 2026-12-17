// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
void receipt_use(Host& h, net::ConnId who, int sequence, int hand = 0) {
    h.network.receive(who, h.play("use_item_on").varint(hand).position({1, -1, 2}).varint(1)
                       .f32(0.5f).f32(1).f32(0.5f).boolean(false).boolean(false).varint(sequence).take());
}

void publish_input(Host& h) {
    h.sessions.process(h.network, h.out, *h.engine);
    h.sessions.publish(*h.engine, h.out);
    h.out.flush();
}

CIRCUIT_TEST("block receipts follow the connection publication boundary across rule and camera profiles") {
    using enum view::ChunkProjection;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto [rules, camera] : {std::pair{identity_rules, current}, std::pair{player_rules, first_generation},
                                     std::pair{player_rules, current}}) {
            Host h(version, rules, nullptr, 0, false, {}, false, 2, false, runtime::server_engine_factory(),
                   std::numeric_limits<std::size_t>::max(), camera);
            h.join();
            h.tick();
            const std::vector<int> kind{h.packet("block_changed_ack")};
            const auto expect = [&](std::initializer_list<int> sequence, int maximum) {
                std::vector<Bytes> want;
                if (rules == player_rules && camera == current)
                    want.push_back(h.wire.block_changed_ack(maximum));
                else for (auto s : sequence) want.push_back(h.wire.block_changed_ack(s));
                require(h.selected(kind) == want, "exact receipt list for this publication");
            };
            require(h.selected(kind).empty(), "no action at login");
            for (int sequence : {17, 7, 17, 0}) receipt_use(h, h.id, sequence);
            h.tick();
            expect({17, 7, 17, 0}, 17);
            receipt_use(h, h.id, 131);
            receipt_use(h, h.id, 19);
            h.tick();
            expect({131, 19}, 131);
            receipt_use(h, h.id, 0);
            receipt_use(h, h.id, 0);
            h.tick();
            expect({0, 0}, 0);
            receipt_use(h, h.id, 0);
            h.tick();
            expect({0}, 0);
            for (int sequence : {0, 98, 68}) receipt_use(h, h.id, sequence);
            h.tick();
            expect({0, 98, 68}, 98);
            receipt_use(h, h.id, 0);
            h.tick();
            expect({0}, 0);
            for (int sequence : {98, 68}) receipt_use(h, h.id, sequence);
            h.tick();
            expect({98, 68}, 98);
            receipt_use(h, h.id, 91);
            h.input(h.play("client_tick_end").take());
            receipt_use(h, h.id, 14);
            h.tick();
            expect({91, 14}, 91);
            receipt_use(h, h.id, 22);
            receipt_use(h, h.id, 42);
            receipt_use(h, h.id, 30);
            h.tick();
            expect({22, 42, 30}, 42);
            h.input(h.play("use_item").varint(0).varint(95).f32(0).f32(0).take());
            receipt_use(h, h.id, 63);
            h.input(h.play("use_item").varint(0).varint(2).f32(0).f32(0).take());
            h.tick();
            expect({95, 63, 2}, 95);
            h.input(h.play("player_action").varint(0).position({1, -1, 2}).i8(1).varint(91).take());
            receipt_use(h, h.id, 46);
            h.input(h.play("player_action").varint(1).position({1, -1, 2}).i8(1).varint(45).take());
            h.tick();
            expect({91, 46, 45}, 91);
            const auto time = h.engine->time();
            receipt_use(h, h.id, 59);
            receipt_use(h, h.id, 33);
            publish_input(h);
            expect({59, 33}, 59);
            receipt_use(h, h.id, 33);
            publish_input(h);
            expect({33}, 33);
            require(h.engine->time() == time, "frozen publication does not advance the engine");
            publish_input(h);
            h.tick();
            require(h.selected(kind).empty(), "no stale receipt on idle publication or resume");
        }
    }
}

CIRCUIT_TEST("block receipts preserve signed inputs and exclude spectator actions without a receipt") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.command("gamemode spectator");
        h.tick();
        require(h.sessions.find(h.id)->profile.game_mode == 3, "spectator action filter active");
        const std::vector<int> kind{h.packet("block_changed_ack")};
        receipt_use(h, h.id, 7);
        receipt_use(h, h.id, -1);
        receipt_use(h, h.id, 0);
        h.tick();
        require(h.selected(kind) == std::vector<Bytes>{h.wire.block_changed_ack(7), h.wire.block_changed_ack(-1),
                                                       h.wire.block_changed_ack(0)}, "keep the signed sequence list intact");
        const auto limit = std::numeric_limits<std::int32_t>::max();
        h.input(h.play("use_item").varint(0).varint(limit - 1).f32(0).f32(0).take());
        h.input(h.play("player_action").varint(5).position({1, -1, 2}).i8(1).varint(limit).take());
        receipt_use(h, h.id, 0);
        h.tick();
        require(h.selected(kind) == std::vector<Bytes>{h.wire.block_changed_ack(limit - 1)},
                "only acknowledged actions contribute to the maximum");
    }
}

CIRCUIT_TEST("block receipts keep the two survival players and the next generation independent") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        const std::vector<int> kind{h.packet("block_changed_ack")};
        std::size_t offset{};
        receipt_use(h, h.id, 41);
        receipt_use(h, bob, 41);
        receipt_use(h, h.id, 19);
        receipt_use(h, bob, 53);
        h.tick();
        require(h.selected(kind) == std::vector<Bytes>{h.wire.block_changed_ack(41)} &&
                h.selected(bob, offset, kind) == std::vector<Bytes>{h.wire.block_changed_ack(53)}, "one maximum per sender");
        const auto old = h.id;
        receipt_use(h, h.id, 65538);
        h.network.leave(old);
        h.join();
        require(old.slot == h.id.slot && old.generation != h.id.generation, "same slot, new generation");
        h.read = 0;
        h.tick();
        receipt_use(h, h.id, 7);
        h.tick();
        require(h.selected(kind) == std::vector<Bytes>{h.wire.block_changed_ack(7)} &&
                h.selected(bob, offset, kind).empty(), "no inheritance or cross-recipient delivery");
    }
}
} // namespace
} // namespace circuit::test::avatar
