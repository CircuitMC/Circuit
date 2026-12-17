// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
struct Predict : Host {
    net::ConnId watcher;
    std::size_t offset{};
    std::vector<int> kinds{packet("block_update"), packet("block_changed_ack")};
    const protocol::ContentTables& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
    server::BlockPalette palette{tables, *evidence::ContentMapping::for_game_version(bundle.schema.content_release)};

    bool recorded;
    explicit Predict(const char* version, view::ChunkProjection camera = view::ChunkProjection::current)
        : Host(version, player_rules, nullptr, 1, true, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), camera),
          recorded(camera == view::ChunkProjection::first_generation) {
        join();
        auto peer = network.connect(bundle.protocol);
        watcher = peer->id();
        network.admit({peer, {protocol::Uuid{2, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(watcher, play("accept_teleportation").varint(1).take());
        tick();
        give(36, items::stone);
        tick();
        mine();
        other();
    }

    std::vector<Bytes> mine() { return selected(kinds); }
    std::vector<Bytes> other() { return selected(watcher, offset, kinds); }
    Bytes update(BlockPos at, BlockState s) const {
        return wire.block_update({at.x, at.y, at.z}, palette.wire(s));
    }
    void click(int sequence, BlockPos at = {1, -1, 2}, int face = 1) {
        input(play("use_item_on").varint(0).position({at.x, at.y, at.z}).varint(face).f32(0.5f).f32(1).f32(0.5f)
                  .boolean(false).boolean(false).varint(sequence).take());
    }

    std::vector<Bytes> after_two_clicks(std::vector<Bytes> updates, int first, int second) {
        if (recorded) updates.push_back(wire.block_changed_ack(first));
        updates.push_back(wire.block_changed_ack(second));
        return updates;
    }
    void publish_only() {
        sessions.process(network, out, *engine);
        sessions.publish(*engine, out);
        out.flush();
    }
};

constexpr BlockPos base{1, -1, 2}, above{1, 0, 2};
} // namespace

CIRCUIT_TEST("private block corrections reach only the predictor and precede the shared change") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Predict p(version);
        const auto floor = p.update(base, blocks::stone()), stone = p.update(above, blocks::stone());
        p.click(1);
        p.tick();
        require(p.mine() == std::vector<Bytes>{floor, stone, stone, p.wire.block_changed_ack(1)} &&
                p.other() == std::vector<Bytes>{stone}, "only one shared write, both private cells before it");
        p.publish_only();
        require(p.mine().empty() && p.other().empty(), "unchanged clock does not repeat a reply");
        p.click(2);
        p.tick();
        require(p.mine() == std::vector<Bytes>{floor, stone, p.wire.block_changed_ack(2)} &&
                p.other().empty(), "occupied destination keeps the rejection correction once");
        p.click(3, above, 5);
        p.tick();
        const auto adjacent = p.update({2, 0, 2}, blocks::stone());
        require(p.mine() == std::vector<Bytes>{stone, adjacent, adjacent, p.wire.block_changed_ack(3)} &&
                p.other() == std::vector<Bytes>{adjacent}, "side placement is addressed by the face, not the eye");
    }
}

CIRCUIT_TEST("private block corrections retain the committed block pair before a later write") {
    for (auto camera : {view::ChunkProjection::first_generation, view::ChunkProjection::current})
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Predict p(version, camera);
        const auto floor = p.update(base, blocks::stone()), stone = p.update(above, blocks::stone());
        p.click(1);
        p.click(2);
        p.tick({place(above, blocks::air()), place(above, blocks::lamp(false))});
        const auto lamp = p.update(above, blocks::lamp(false));
        require(p.mine() == p.after_two_clicks({floor, stone, floor, stone, lamp}, 1, 2) &&
                p.other() == std::vector<Bytes>{lamp}, "success, rejection and override before the receipts");
    }
}

CIRCUIT_TEST("private block corrections restore the final block after a same-tick cancellation without a shared delta") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Predict p(version);
        p.click(6);
        p.tick({place(above, blocks::air())});
        require(p.engine->block(level, above) == blocks::air() && p.engine->changes().blocks.empty(),
                "same-tick cancellation leaves no shared change");
        require(p.mine() == std::vector<Bytes>{p.update(base, blocks::stone()), p.update(above, blocks::stone()),
                                              p.update(above, blocks::air()), p.wire.block_changed_ack(6)} &&
                p.other().empty(), "only the predictor needs a terminal correction");
    }
}

CIRCUIT_TEST("private block corrections wait for the committed command even after a frozen input acknowledgement") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Predict p(version);
        p.click(5);
        p.publish_only();
        require(p.mine() == std::vector<Bytes>{p.wire.block_changed_ack(5)} && p.other().empty() &&
                p.engine->block(level, above) == blocks::air(), "no predicted writes before the engine advances");
        p.publish_only();
        require(p.mine().empty() && p.other().empty(), "nothing pending except the uncommitted command");
        p.tick();
        const auto stone = p.update(above, blocks::stone());
        require(p.mine() == std::vector<Bytes>{p.update(base, blocks::stone()), stone, stone} &&
                p.other() == std::vector<Bytes>{stone}, "one reply at commit, no extra acknowledgement");
    }
}

CIRCUIT_TEST("private block corrections do not transfer to a reused connection slot") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Predict p(version);
        const auto old = p.id;
        p.click(4);
        p.network.leave(old);
        p.join();
        require(old.slot == p.id.slot && old.generation != p.id.generation, "reused connection slot");
        p.read = 0;
        p.tick();
        require(p.mine().empty() && p.other() == std::vector<Bytes>{p.update(above, blocks::stone())},
                "the original action commits once and the replacement gets only its own baseline");
    }
}

CIRCUIT_TEST("private block corrections respect unloaded columns and reach an existing watcher under soft pressure") {
    struct Pressure final : net::Peer {
        explicit Pressure(std::shared_ptr<net::Peer> peer) : target(std::move(peer)) {}
        net::ConnId id() const override { return target->id(); }
        std::int32_t protocol() const override { return target->protocol(); }
        bool closed() const override { return target->closed(); }
        std::size_t queued_bytes() const override { return queued; }
        std::shared_ptr<net::Peer> target;
        std::size_t queued{9};
    };
    struct Queue final : net::Inbox {
        explicit Queue(net::Inbox& in) : input(in) {}
        net::InboundBatch take_batch() override {
            auto batch = input.take_batch();
            for (auto& e : batch.events)
                if (auto* join = std::get_if<net::JoinRequest>(&e.payload))
                    join->peer = pressure = std::make_shared<Pressure>(join->peer);
            return batch;
        }
        net::Inbox& input;
        std::shared_ptr<Pressure> pressure;
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 1, false, {}, false, 2, false, runtime::server_engine_factory(), 8);
        const std::vector<int> replies{h.packet("block_update"), h.packet("block_changed_ack"), h.packet("chunk_batch_finished")};
        Queue in(h.network);
        h.join();
        h.sessions.process(in, h.out, *h.engine);
        h.tick();
        h.give(36, items::stone);
        h.tick();
        require(h.selected(replies).empty(), "no delivered baseline above the limit");
        const auto use = [&](int sequence) {
            h.input(h.play("use_item_on").varint(0).position({1, -1, 2}).varint(1).f32(0.5f).f32(1).f32(0.5f)
                     .boolean(false).boolean(false).varint(sequence).take());
            h.tick();
        };
        use(7);
        require(h.selected(replies) == std::vector<Bytes>{h.wire.block_changed_ack(7)} &&
                h.engine->block(level, above) == blocks::air(), "no writes or block packets for an unseen column");
        in.pressure->queued = 8;
        h.tick();
        const auto baseline = h.selected(replies);
        require(baseline.size() == 1 && protocol::open_packet(baseline[0])->id == replies.back(), "deliver at limit");
        in.pressure->queued = 9;
        use(8);
        const auto floor = h.wire.block_update({1, -1, 2}, 1), stone = h.wire.block_update({1, 0, 2}, 1);
        require(h.selected(replies) == std::vector<Bytes>{floor, stone, stone, h.wire.block_changed_ack(8)},
                "required corrections still reach the recipient while new deliveries wait");
        in.pressure->queued = 0;
        h.tick();
        require(h.selected({replies[0], replies[1]}).empty(), "resuming the remaining columns sends no old correction");
    }
}

CIRCUIT_TEST("private block corrections observe an empty hand after spending the last block") {
    for (auto camera : {view::ChunkProjection::first_generation, view::ChunkProjection::current})
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Predict p(version, camera);
        p.command("gamemode survival");
        p.tick();
        require(p.sessions.find(p.id)->profile.game_mode == 0, "start in survival");
        p.mine();
        p.other();
        p.click(1);
        p.click(2, {2, -1, 2});
        p.tick();
        const auto stone = p.update(above, blocks::stone());
        require(p.engine->player(player)->slots[36] == ItemStack{} &&
                p.engine->block(level, {2, 0, 2}) == blocks::air(), "one use, one empty hand");
        require(p.mine() == p.after_two_clicks({
                    p.update(base, blocks::stone()), stone, p.update({2, -1, 2}, blocks::stone()),
                    p.update({2, 0, 2}, blocks::air()), stone}, 1, 2) &&
                p.other() == std::vector<Bytes>{stone}, "the failed second placement corrects only its actor");
    }
}

CIRCUIT_TEST("private block corrections keep matching sequences from two actors separate") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Predict p(version);
        p.network.receive(p.watcher, p.play("set_creative_mode_slot").i16(45).varint(1)
                          .varint(p.item(items::stone)).varint(0).varint(0).take());
        p.tick();
        p.click(8);
        p.network.receive(p.watcher, p.play("use_item_on").varint(1).position({2, -1, 2}).varint(1)
                          .f32(0.5f).f32(1).f32(0.5f).boolean(false).boolean(false).varint(8).take());
        p.tick();
        const auto a = p.update(above, blocks::stone()), b = p.update({2, 0, 2}, blocks::stone());
        const auto ack = p.wire.block_changed_ack(8);
        require(p.mine() == std::vector<Bytes>{p.update(base, blocks::stone()), a, a, b, ack} &&
                p.other() == std::vector<Bytes>{p.update({2, -1, 2}, blocks::stone()), b, a, b, ack},
                "two private replies to different hands and the same pair of shared deltas");
    }
}

CIRCUIT_TEST("private block corrections fit the default replay command limit with a single net block change") {
    for (auto camera : {view::ChunkProjection::first_generation, view::ChunkProjection::current}) {
        Predict p("java-1.21.8", camera);
        constexpr int count = 4096;
        for (int i = 1; i <= count; ++i) p.click(i);
        p.tick();
        const auto floor = p.update(base, blocks::stone()), stone = p.update(above, blocks::stone());
        const auto frames = p.mine();
        require(frames.size() == 2 * count + 1 + (p.recorded ? count : 1) && frames[count * 2] == stone &&
                p.other() == std::vector<Bytes>{stone}, "a replay-sized batch fits in the outbound frame budget");
        for (int i = 0; i < count; ++i) {
            require(frames[2 * i] == floor && frames[2 * i + 1] == stone, "all successful and rejected pairs");
            if (p.recorded) require(frames[2 * count + i + 1] == p.wire.block_changed_ack(i + 1), "authoritative sequence retained");
        }
        require(frames.back() == p.wire.block_changed_ack(count), "final receipt acknowledges all attempts");
    }
}

CIRCUIT_TEST("private block corrections distinguish two toggles with no net lever change") {
    for (auto camera : {view::ChunkProjection::first_generation, view::ChunkProjection::current})
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Predict p(version, camera);
        constexpr BlockPos lamp{2, 0, 2};
        const auto off = blocks::lever(false, Direction::south, blocks::LeverFace::floor);
        const auto on = blocks::lever(true, Direction::south, blocks::LeverFace::floor);
        p.tick({place(lamp, blocks::lamp(false)), place(above, off)});
        p.mine();
        p.other();
        p.click(5, above, 5);
        p.click(6, above, 5);
        p.tick();
        const auto lit = p.update(lamp, blocks::lamp(true));
        require(p.engine->block(level, above) == off && p.engine->block(level, lamp) == blocks::lamp(true),
                "the lever returns immediately and the lamp turns off later");
        p.kinds.push_back(p.packet("section_blocks_update"));
        auto shared = lit;
        if (!p.recorded) {
            // In local section (0,0,0), the lever at packed coordinate
            // 0x120 precedes the lamp at 0x220 in the shared update.
            shared = protocol::Writer{}.varint(p.packet("section_blocks_update")).i64(0).varint(2)
                         .varlong(std::int64_t{p.palette.wire(off)} * 4096 + 0x120)
                         .varlong(std::int64_t{p.palette.wire(blocks::lamp(true))} * 4096 + 0x220).take();
        }
        require(p.mine() == p.after_two_clicks({p.update(above, on), lit, p.update(above, off), lit, shared}, 5, 6) &&
                p.other() == std::vector<Bytes>{shared}, "private corrections, shared terminal update and receipts");
    }
}

CIRCUIT_TEST("private block corrections bound staging when eight watchers resume a long freeze") {
    for (auto camera : {view::ChunkProjection::first_generation, view::ChunkProjection::current}) {
        Host h("java-1.21.8", player_rules, nullptr, 1, false, {}, false, 8, false,
               runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(), camera);
        std::array<net::ConnId, 8> actors;
        for (std::size_t i = 0; i < actors.size(); ++i) {
            auto peer = h.network.connect(h.bundle.protocol);
            actors[i] = peer->id();
            const net::Identity who{protocol::Uuid{9, i + 1}.text(), "User" + std::to_string(i), false, {}};
            h.network.admit({peer, who, "en_us", 2, 127, 1});
            h.network.receive(actors[i], h.play("accept_teleportation").varint(1).take());
        }
        h.tick();
        for (auto actor : actors)
            h.network.receive(actor, h.play("set_creative_mode_slot").i16(36).varint(1)
                              .varint(h.item(items::stone)).varint(0).varint(0).take());
        h.tick();
        const std::vector<int> kinds{h.packet("block_update"), h.packet("block_changed_ack")};
        std::array<std::size_t, 8> offsets{};
        for (std::size_t i = 0; i < actors.size(); ++i)
            offsets[i] = h.network.delivered(actors[i]).frames.size();
        // One bounded prefix per connection and service loop. At half of the
        // live command queue capacity the host stops accepting more while frozen.
        for (int prefix = 0; prefix < 64; ++prefix) {
            for (int i = 0; i < 64; ++i) {
                const auto use = h.play("use_item_on").varint(0).position({1, -1, 2}).varint(1)
                                  .f32(0.5f).f32(1).f32(0.5f).boolean(false).boolean(false)
                                  .varint(64 * prefix + i + 1).take();
                for (auto actor : actors) h.network.receive(actor, use);
            }
            h.sessions.process(h.network, h.out, *h.engine);
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
        }
        require(h.queue.size() == 32768, "all clicks retained for the first real step");
        for (std::size_t i = 0; i < actors.size(); ++i) {
            const auto acks = h.selected(actors[i], offsets[i], kinds);
            const int step = camera == view::ChunkProjection::first_generation ? 1 : 64;
            require(acks.size() == static_cast<std::size_t>(4096 / step), "only acknowledgements before advancing");
            for (int j = 0; j < 4096 / step; ++j)
                require(acks[j] == h.wire.block_changed_ack(step * (j + 1)), "frozen receipt order");
        }
        h.sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        h.sessions.publish(*h.engine, h.out);
        require(h.out.pending() < 65536, "leave room for other frames within the producer budget");
        h.out.flush();
        const auto floor = h.wire.block_update({1, -1, 2}, 1), stone = h.wire.block_update({1, 0, 2}, 1);
        for (std::size_t i = 0; i < actors.size(); ++i) {
            const auto frames = h.selected(actors[i], offsets[i], kinds);
            require(frames.size() == 8193 && frames.back() == stone, "one final shared block, no repeated receipt");
            for (int j = 0; j < 4096; ++j)
                require(frames[2 * j] == floor && frames[2 * j + 1] == stone, "per-connection order across flushes");
        }
    }
}
} // namespace circuit::test::avatar
