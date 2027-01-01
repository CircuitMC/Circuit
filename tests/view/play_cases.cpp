// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/sessions.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../support/net_fakes.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <stdexcept>

namespace {
using namespace circuit;
using namespace circuit::test;
using namespace std::chrono_literals;
using net::ConnId;
using net::Bytes;
using Clock = view::Sessions::Clock;
constexpr auto level = DimensionId::overworld;

struct Play {
    const VersionBundle& bundle;
    std::unique_ptr<runtime::Engine> engine;
    CommandQueue commands;
    view::Sessions sessions;
    server::Wire wire;
    MemoryNetwork network;
    MemoryOutbox out{network};
    std::map<ConnId, std::size_t> read;
    Clock::time_point now{};
    explicit Play(const char* version, std::uint8_t cap = 2) : bundle(**BundleRegistry::select_for_simulation(version)),
        engine(runtime::server_engine_factory()(bundle, 7, {}, nullptr)),
        sessions(bundle, {8, cap, 2, 64, 1000, [](const net::Identity& p) {
            if (p.name == "far") return Vec3{0.5, 80, 0.5};
            return Vec3{p.name == "alice" ? 0.5 : 8.5, 0, 0.5};
        }, 1}, commands), wire(bundle.protocol) {}

    ConnId join(std::uint64_t identity, std::string name) {
        auto peer = network.connect(bundle.protocol);
        network.admit({peer, {protocol::Uuid{1, identity}.text(), std::move(name), false, {}}, "en_us", 2, 127, 1});
        network.receive(peer->id(), play("accept_teleportation").varint(1).take());
        return peer->id();
    }
    protocol::Writer play(std::string_view name) const {
        protocol::Writer out;
        out.varint(wire.serverbound(protocol::State::play, name));
        return out;
    }
    int id(std::string_view name) const {
        return wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name);
    }
    int stone() const { return protocol::ContentTables::for_protocol(bundle.protocol)->item_id("minecraft:stone").value(); }
    void take() { sessions.process(network, out, *engine, {}, now); }
    void tick(std::vector<CommandBody> extra = {}) {
        take();
        for (auto& body : extra) commands.admit(std::move(body)).value();
        sessions.prepare_tick(*engine);
        engine->advance(commands.drain());
        std::vector<TraceRecord> seen;
        sessions.publish(*engine, out, [&](const auto& e) { seen.push_back(e); });
        require(engine->trace().empty() && seen == engine->events(), "all G12 events in order without diagnostic trace");
        out.flush();
    }
    std::vector<Bytes> packets(ConnId peer, std::vector<int> kinds = {}) {
        std::vector<Bytes> result;
        const auto& frames = network.delivered(peer).frames;
        auto& i = read[peer];
        while (i < frames.size()) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network.threshold());
            decoder.feed(frames.at(i++)).value();
            auto data = decoder.next().value().value();
            require(!decoder.buffered(), "frame has one packet");
            if (kinds.empty() || std::ranges::find(kinds, protocol::open_packet(data).value().id) != kinds.end())
                result.push_back(std::move(data));
        }
        return result;
    }
    Bytes click(int state, int slot) const {
        // Predict no changed slots and an empty cursor in both layouts.
        return play("container_click").varint(0).varint(state).i16(static_cast<std::int16_t>(slot))
                    .i8(0).varint(0).varint(0).u8(0).take();
    }
    Bytes use(protocol::WirePosition at, int seq) const {
        return play("use_item_on").varint(0).position(at).varint(1).f32(0.5f).f32(1).f32(0.5f)
                    .boolean(false).boolean(false).varint(seq).take();
    }
};

CIRCUIT_TEST("play stream sends two discharges in firing order and filters each level effect by range") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice"), b = s.join(2, "far");
        s.tick();
        constexpr BlockPos first{15, 0, 10}, second{15, 0, 2};
        s.tick({place(first, blocks::dispenser(Direction::east)), insert(first, 0, items::stone, 1),
                place(second, blocks::dispenser(Direction::east)), insert(second, 0, items::stone, 1)});
        s.tick({place(first.relative(Direction::west), blocks::redstone_block()),
                place(second.relative(Direction::west), blocks::redstone_block())});
        s.tick();
        s.tick();
        s.packets(a);
        s.packets(b);
        s.tick();
        const std::vector<int> selected{s.id("add_entity"), s.id("set_entity_data"), s.id("level_event")};
        const auto near = s.packets(a, selected), far = s.packets(b, selected);
        require(near.size() == 8 && far.size() == 4, "horizontal entity visibility and spherical level events");
        for (int i : {0, 1}) {
            const protocol::WirePosition at{15, 0, i ? 2 : 10};
            require(protocol::open_packet(near[4*i])->id == selected[0] && protocol::open_packet(near[4*i+1])->id == selected[1] &&
                    near[4*i+2] == s.wire.level_event(1000, at, 0) && near[4*i+3] == s.wire.level_event(2000, at, 5),
                    "one complete spawn before each sound and smoke");
        }
        s.sessions.publish(*s.engine, s.out, [](const auto&) { require(false, "repeated event"); });
        require(!s.out.pending(), "no frozen replay");
    }
}

CIRCUIT_TEST("play stream handles a transient entity and delivers a pickup before removal to both viewers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice"), b = s.join(2, "bob");
        s.tick();
        for (auto id : {a, b}) {
            auto packets = s.packets(id, {s.id("chunk_batch_finished"), s.id("add_entity")});
            require(packets.size() == 2 && packets[0] == s.wire.chunk_batch_finished(32), "batch before peer spawn");
        }
        const auto item = SpawnItem{{0.5, 0.2, 0.5}, {}, {items::stone, 3}};
        s.tick({item, RemoveEntity{{1}}});
        require(!s.engine->entity(level, {1}), "no final entity");
        for (auto id : {a, b}) {
            const auto packets = s.packets(id, {s.id("add_entity"), s.id("set_entity_data"), s.id("remove_entities")});
            require(packets.size() == 3 && packets[1] == s.wire.item_metadata(3, {s.stone(), 3}) &&
                    packets[2] == s.wire.remove_entities({3}), "transient entity retained in G12 order");
        }
        s.tick({item});
        s.packets(a);
        s.packets(b);
        s.tick();
        for (auto id : {a, b}) {
            const auto packets = s.packets(id, {s.id("take_item_entity"), s.id("remove_entities")});
            require(packets.size() == 2 && packets[0] == s.wire.take_item_entity(4, id == a ? 1 : 2, 3) &&
                    packets[1] == s.wire.remove_entities({4}), "viewer-local collector and removal order");
        }
        require(s.engine->player({1, 1})->slots[36].count == 3 && !s.engine->player({1, 2}), "only collector took items");
    }
}

CIRCUIT_TEST("item pickups on one tick retain each viewer's numbers and publish one final stack") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice");
        s.tick();
        // Alice sees both drops before Bob joins. Bob sees Alice first.
        s.tick({SpawnItem{{-0.5, 0.2, 0.5}, {}, {items::stone, 2}, 2},
                SpawnItem{{1.5, 0.2, 0.5}, {}, {items::stone, 3}, 2}});
        const auto b = s.join(2, "bob");
        s.tick();
        s.packets(a);
        s.packets(b);
        s.tick();
        const std::vector<int> types{s.id("take_item_entity"), s.id("container_set_slot"),
                                     s.id("remove_entities"), s.id("container_set_content")};
        require(s.packets(a, types) == std::vector<Bytes>{s.wire.take_item_entity(2, 1, 2), s.wire.take_item_entity(3, 1, 3),
                    s.wire.container_slot(0, 2, 36, {s.stone(), 5}), s.wire.remove_entities({2}), s.wire.remove_entities({3})},
                "collector gets the final stack before either removal");
        require(s.packets(b, types) == std::vector<Bytes>{s.wire.take_item_entity(3, 2, 2), s.wire.remove_entities({3}),
                    s.wire.take_item_entity(4, 2, 3), s.wire.remove_entities({4})},
                "observer keeps immediate removals and receives no slot update");
    }
}

CIRCUIT_TEST("orb value precedes next-tick pickup and removal for both players") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice"), b = s.join(2, "bob");
        s.tick();
        s.packets(a);
        s.packets(b);
        s.tick({SummonEntity{"minecraft:experience_orb", {0.5, 0.2, 0.5}, {}, 80, 0, 5, 1, 0}});
        for (auto id : {a, b}) {
            std::vector<Bytes> expected;
            if (s.wire.orbs_are_entities()) expected.push_back(s.wire.orb_metadata(3, 5));
            require(s.packets(id, {s.id("set_entity_data")}) == expected, "initial orb metadata");
        }
        s.tick();
        for (auto id : {a, b}) {
            std::vector<Bytes> expected;
            if (s.wire.orbs_are_entities()) expected.push_back(s.wire.orb_metadata(3, 5));
            expected.push_back(s.wire.take_item_entity(3, id == a ? 1 : 2, 1));
            expected.push_back(s.wire.remove_entities({3}));
            if (id == a) {
                const auto xp = s.engine->player({1, 1}).value();
                expected.push_back(s.wire.set_experience(xp.xp_progress, xp.xp_level, xp.xp_total));
            }
            const auto packets = s.packets(id, {s.id("set_entity_data"), s.id("take_item_entity"), s.id("remove_entities"),
                                                s.id("set_experience")});
            require(packets == expected, "each observer sees the orb update before collection");
        }
    }
}

CIRCUIT_TEST("play stream sends beacon data after its block and after a late observer's column") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice");
        s.tick();
        s.packets(a);
        s.tick({place({2, 1, 1}, blocks::beacon())});
        auto tag = protocol::nbt::Tag::compound();
        tag.set("Levels", protocol::nbt::Tag::int_(0));
        const auto beacon = s.wire.block_entity_data({2, 1, 1}, 15, tag);
        const std::vector<int> kinds{s.id("block_update"), s.id("block_entity_data"), s.id("chunk_batch_finished")};
        const auto packets = s.packets(a, kinds);
        require(packets.size() == 3 && packets.front() == s.wire.chunk_batch_finished(17) &&
                protocol::open_packet(packets[1])->id == kinds[0] && packets.back() == beacon,
                "finish the view, then block and independently encoded data");
        const auto b = s.join(2, "bob");
        s.tick();
        require(s.packets(a, kinds).empty() && s.packets(b, kinds) == std::vector<Bytes>{s.wire.chunk_batch_finished(32), beacon},
                "only fresh observer gets the baseline");
        s.tick();
        require(s.packets(a, kinds).empty() && s.packets(b, kinds) == std::vector<Bytes>{s.wire.chunk_batch_finished(17)},
                "the final batch does not resend the beacon");
    }
}

CIRCUIT_TEST("block receipts keep every sequence in order under the default rules") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice"), b = s.join(2, "bob");
        s.tick();
        s.tick({place({0, -1, 2}, blocks::stone())});
        s.packets(a);
        s.packets(b);
        s.network.receive(a, s.play("set_creative_mode_slot").i16(36).varint(1).varint(s.stone()).varint(0).varint(0).take());
        for (int sequence : {17, 7, 17, 0}) s.network.receive(a, s.use({0, -1, 2}, sequence));
        s.tick();
        require(s.engine->block(level, {0, 0, 2}) == blocks::stone(), "creative placement committed");
        const std::vector<int> kind{s.id("block_changed_ack")};
        require(s.packets(a, kind) == std::vector<Bytes>{s.wire.block_changed_ack(17), s.wire.block_changed_ack(7),
                                                        s.wire.block_changed_ack(17), s.wire.block_changed_ack(0)}
                && s.packets(b, kind).empty(), "no coalescing or delivery to a watcher");
    }
}

CIRCUIT_TEST("play stream admits raw creative placement and break and corrects only the predictor") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice"), b = s.join(2, "bob");
        s.tick();
        s.tick({place({0, -1, 2}, blocks::stone())});
        s.packets(a);
        s.packets(b);
        s.network.receive(a, s.play("set_creative_mode_slot").i16(36).varint(1).varint(s.stone()).varint(0).varint(0).take());
        s.network.receive(a, s.use({0, -1, 2}, 7));
        s.tick();
        require(s.engine->block(level, {0, 0, 2}) == blocks::stone(), "same tick placement sees admitted item");
        const std::vector<int> relevant{s.id("block_update"), s.id("block_changed_ack")};
        const auto placed = s.packets(a, relevant);
        require(placed.size() == 2 && placed[1] == s.wire.block_changed_ack(7) &&
                s.packets(b, relevant) == std::vector<Bytes>{placed[0]}, "only actor gets acknowledgement after update");
        s.network.receive(a, s.play("player_action").varint(0).position({0, 0, 2}).i8(1).varint(8).take());
        s.tick();
        require(s.packets(a, relevant) == std::vector<Bytes>{s.wire.block_update({0, 0, 2}, 0), s.wire.block_changed_ack(8)},
                "creative break and ack");
        s.packets(b);
        s.network.receive(a, s.use({0, 0, 30}, 9));
        s.take();
        s.sessions.publish(*s.engine, s.out);
        s.out.flush();
        require(s.packets(a) == std::vector<Bytes>{s.wire.block_update({0, 0, 30}, 0), s.wire.block_update({0, 1, 30}, 0),
                                            s.wire.block_changed_ack(9)} && s.packets(b).empty(), "frozen prediction correction");
    }
}

CIRCUIT_TEST("play stream distinguishes stale inventory state from a wrong slot or cursor prediction") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice"), b = s.join(2, "bob");
        s.tick({SetPlayerSlot{{1, 1}, 36, {items::stone, 2}}, SetPlayerSlot{{1, 2}, 36, {items::stone, 2}}});
        s.packets(a);
        s.packets(b);
        s.network.receive(a, s.click(1, 36));
        s.network.receive(b, s.click(0, 36));
        s.tick();
        const std::vector<int> types{s.id("container_set_content"), s.id("container_set_slot"), s.id("set_cursor_item")};
        const server::WireStack stone{s.stone(), 2};
        require(s.packets(a, types) == std::vector<Bytes>{s.wire.container_slot(0, 2, 36, {}), s.wire.cursor_item(stone)},
                "local corrections for matching window state");
        require(s.packets(b, types) == std::vector<Bytes>{s.wire.container_content(0, 2, std::vector<server::WireStack>(46), stone)},
                "full resend for stale window state");
        require(s.engine->player({1, 1})->cursor == s.engine->player({1, 2})->cursor, "predictions do not change rules");
    }
}

CIRCUIT_TEST("play stream keeps click predictions across a freeze and preserves admissions on overflow") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice");
        s.tick({SetPlayerSlot{{1, 1}, 36, {items::stone, 2}}});
        s.packets(a);
        const auto first = s.commands.next_admission();
        s.commands = CommandQueue(1, first);
        // Predict an empty slot and an empty cursor. Only the slot prediction is correct.
        s.network.receive(a, s.play("container_click").varint(0).varint(1).i16(36).i8(0).varint(0)
                                .varint(1).i16(36).u8(0).u8(0).take());
        s.take();
        s.sessions.publish(*s.engine, s.out);
        s.out.flush();
        const std::vector<int> types{s.id("container_set_content"), s.id("container_set_slot"), s.id("set_cursor_item")};
        require(s.packets(a, types).empty() && s.commands.size() == 1, "no correction before the tick");

        s.tick();
        require(s.packets(a, types) == std::vector<Bytes>{s.wire.cursor_item({s.stone(), 2})},
                "the queued prediction survives the freeze and suppresses only the slot echo");

        s.network.receive(a, s.click(1, 37));
        s.take();
        s.network.receive(a, s.click(1, 38));
        s.take();
        const auto pending = s.commands.drain();
        require(s.sessions.find(a) && pending.size() == 1 && pending.front().admission == first + 1 &&
                contracts::get<ContainerClick>(pending.front().body).slot == 37 && s.commands.next_admission() == first + 2,
                "the earlier batch keeps its slot and admission when a full queue rejects the next click");
    }
}

CIRCUIT_TEST("play stream uses a wall clock for two keep alive rounds with wrong and late generations") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice"), b = s.join(2, "bob");
        const auto poll = [&] { s.take(); s.out.flush(); };
        // A single long turn would count as one second.
        const auto pass = [&](std::chrono::milliseconds time) {
            for (; time > 500ms; time -= 500ms) {
                s.now += 500ms;
                poll();
            }
            s.now += time;
        };
        const auto reply = [&](ConnId id, std::int64_t value) { s.network.receive(id, s.play("keep_alive").i64(value).take()); };
        poll();
        s.packets(a);
        s.packets(b);
        pass(14999ms);
        poll();
        require(s.packets(a).empty(), "no early ping");
        s.now += 1ms;
        poll();
        require(s.packets(a) == std::vector<Bytes>{s.wire.keep_alive(1)} && s.packets(b) == std::vector<Bytes>{s.wire.keep_alive(2)},
                "per-connection challenge");
        reply(a, 1);
        poll();
        pass(14999ms);
        poll();
        require(s.sessions.find(b) && s.packets(a).empty(), "one millisecond is left");
        s.now += 1ms;
        reply(b, 2);
        poll();
        require(s.packets(a, {s.id("keep_alive")}) == std::vector<Bytes>{s.wire.keep_alive(3)}, "the next question follows the last by 15 seconds");
        require(!s.sessions.find(b) && s.network.delivered(b).kicked == "translate:disconnect.timeout", "late reply cannot extend a timeout");
        const auto c = s.join(3, "cara");
        poll();
        reply(a, 3);
        poll();
        pass(15s);
        poll();
        reply(c, 4);
        poll();
        require(!s.sessions.find(c) && s.network.delivered(c).kicked == "translate:disconnect.timeout", "a wrong answer ends the connection at once");
        s.network.leave(a);
        const auto fresh = s.join(1, "alice");
        poll();
        require(fresh.slot == a.slot && fresh.generation > a.generation, "reuse");
        pass(15s);
        poll();
        reply(fresh, 5);
        pass(15s);
        poll();
        require(!s.sessions.find(fresh) && s.engine->time() == 0, "old challenge cannot keep replacement alive while frozen");
    }
}

// The delays and the values are from join/latency, where one client answers after 40 and another after 656 milliseconds.
CIRCUIT_TEST("the player list tells the latency of everybody twice a minute") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto near = s.join(1, "near"), far = s.join(2, "far");
        const auto start = s.now;
        std::int64_t question{};
        const auto at = [&](std::chrono::milliseconds time) { s.now = start + time; s.take(); s.out.flush(); };
        const auto reply = [&](ConnId id, std::int64_t value) { s.network.receive(id, s.play("keep_alive").i64(value).take()); };
        const auto told = [&](std::int32_t first, std::int32_t second) {
            const std::vector<std::pair<protocol::Uuid, std::int32_t>> both{{{1, 1}, first}, {{1, 2}, second}};
            const std::vector<Bytes> line{s.wire.player_info_latency(both)};
            const auto info = std::vector<int>{s.id("player_info_update")};
            const auto one = s.packets(near, info), two = s.packets(far, info);
            require(one == line && two == line, std::format("both read {} and {}", first, second));
        };
        at(0ms);
        s.packets(near);
        s.packets(far);
        const auto round = [&](std::chrono::milliseconds from) {
            at(from);
            reply(near, question + 1);
            at(from + 40ms);
            reply(far, question + 2);
            at(from + 656ms);
            question += 2;
        };
        // The questions come every 15 seconds, the list after 30 seconds.
        round(15s);
        require(s.packets(near, {s.id("player_info_update")}).empty(), "nothing before");
        s.packets(far);
        at(29999ms);
        require(s.packets(near, {s.id("player_info_update")}).empty(), "nothing before the time");
        at(30s);
        told(10, 164);
        reply(near, question + 1);
        at(30040ms);
        reply(far, question + 2);
        at(30656ms);
        question += 2;
        round(45s);
        at(60s);
        told(22, 379);
    }
}

CIRCUIT_TEST("play stream appends packet builders to an existing caller buffer") {
    for (auto protocol : {769, 772}) {
        server::Wire wire(protocol);
        protocol::Writer out;
        out.u8(42);
        wire.block_update(out, {1, 2, 3}, 7);
        wire.level_event(out, 2000, {-1, 4, 3}, 5);
        wire.block_changed_ack(out, 9);
        protocol::Writer expected;
        expected.u8(42).raw(wire.block_update({1, 2, 3}, 7)).raw(wire.level_event(2000, {-1, 4, 3}, 5))
                .raw(wire.block_changed_ack(9));
        require(out.bytes() == expected.bytes(), "append leaves prefix and neighbours intact");
    }
}

// Independent G12 fixture: no block delta accompanies the beacon update,
// and the chest event was already in the queue at restore time.
struct Effects final : runtime::Engine {
    runtime::ChangeFeed feed;
    std::vector<TraceRecord> records;
    Tick time() const override { return 3; }
    runtime::Globals globals() const override { return {}; }
    const circuit::gameplay::MapData* map(std::int32_t) const override { return nullptr; }
    const runtime::ChangeFeed& changes() const override { return feed; }
    const std::vector<TraceRecord>& events() const override { return records; }
    const std::vector<ChunkKey>& light_candidates() const override {
        static const std::vector<ChunkKey> none;
        return none;
    }
    Result<BlockState> block(DimensionId, BlockPos) const override { return blocks::chest(); }
    std::optional<gameplay::Motion> piston_motion_at_start(DimensionId, BlockPos) const override { return std::nullopt; }
    Result<std::optional<BlockEntity>> block_entity(DimensionId, BlockPos) const override {
        BlockEntity beacon{};
        beacon.kind = BlockType::beacon;
        beacon.levels = 3;
        return beacon;
    }
    std::optional<runtime::ColumnSnapshot> column(ChunkKey) const override { return std::nullopt; }
    std::optional<Entity> entity(DimensionId, EntityId) const override { throw std::logic_error("no entity"); }
    void advance(const std::vector<Command>&) override { throw std::logic_error("advance"); }
    const std::vector<TraceRecord>& trace() const override { throw std::logic_error("trace"); }
    WorldDump dump() const override { throw std::logic_error("dump"); }
    const runtime::PersistenceChanges& persistence() const override { throw std::logic_error("persistence"); }
    std::pair<std::uint8_t, std::uint8_t> light(DimensionId, BlockPos) const override { throw std::logic_error("light"); }
};

CIRCUIT_TEST("play stream batches dense block changes by section within the peer frame budget") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        const auto a = s.join(1, "alice");
        s.tick();
        // Finish the 49-column baseline before switching to a delta-only fixture.
        s.sessions.publish(*s.engine, s.out);
        s.out.flush();
        require(s.packets(a, {s.id("chunk_batch_finished")}) ==
                std::vector<Bytes>{s.wire.chunk_batch_finished(32), s.wire.chunk_batch_finished(17)}, "complete baseline");
        Effects effects;
        // Five sections contain more changes than the outbox can stage
        // as individual frames. Cover negative X, Y and Z and cross Y=0.
        for (int x = -16; x < 0; ++x)
            for (int y = -64; y < 16; ++y)
                for (int z = -16; z < 0; ++z)
                    effects.feed.blocks.push_back({level, {x, y, z}, blocks::stone()});
        effects.feed.blocks.push_back({level, {512, 0, 0}, blocks::stone()});
        effects.feed.blocks.push_back({DimensionId::the_nether, {-1, 0, -1}, blocks::stone()});
        s.sessions.publish(effects, s.out);
        s.out.flush();

        const auto id = s.id("section_blocks_update");
        const auto frames = s.packets(a, {id, s.id("block_update")});
        require(frames.size() == 5, "send one packet per observed section of this level");
        const auto stone = protocol::ContentTables::for_protocol(s.bundle.protocol)->state_id("minecraft:stone", {}).value();
        for (int section = -4; section <= 0; ++section) {
            auto packet = protocol::open_packet(frames[section + 4]).value();
            const auto position = packet.fields.i64().value();
            require(packet.id == id && (position >> 20) == -1 && (position & 0xfffff) == (section & 0xfffff) &&
                    packet.fields.varint().value() == 4096, "signed section and entry count");
            for (int x = 0; x < 16; ++x)
                for (int y = 0; y < 16; ++y)
                    for (int z = 0; z < 16; ++z) {
                        const auto entry = packet.fields.varlong().value();
                        require((entry >> 12) == stone && (entry & 4095) == x * 256 + z * 16 + y, "wire order XZY");
                    }
            require(!packet.fields.remaining(), "exactly the section's final states");
        }
    }
}

CIRCUIT_TEST("play stream keeps independent block entity changes, restored chest parameters and sound exclusions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version);
        WorldDump saved{};
        constexpr BlockPos chest{1, 0, 0};
        saved.level(level).block_events.push_back({chest, BlockType::chest, 1, 7});
        s.sessions.restore(saved);
        const auto a = s.join(1, "alice"), b = s.join(2, "bob");
        s.tick();
        s.sessions.publish(*s.engine, s.out);
        s.out.flush();
        for (auto id : {a, b})
            require(s.packets(id, {s.id("chunk_batch_finished")}) ==
                    std::vector<Bytes>{s.wire.chunk_batch_finished(32), s.wire.chunk_batch_finished(17)}, "complete baseline");
        Effects effects;
        const auto sound = SoundEvent::flint_and_steel_use;
        const auto packed = static_cast<std::uint64_t>(sound) | (static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(0.75f)) << 32);
        effects.feed.block_entities.emplace_back(level, BlockPos{2, 0, 0});
        effects.records = {{{}, TraceKind::sound_played, chest, packed, 1, 1, level},
                           {{}, TraceKind::level_event, chest, 1000, 0, 0, DimensionId::the_nether},
                           {{}, TraceKind::block_event_executed, chest, static_cast<std::uint64_t>(BlockType::chest), 1, 1, level},
                           {{}, TraceKind::explosion, chest, double_bits(1.5), double_bits(0.5), double_bits(0.5), level}};
        s.sessions.publish(effects, s.out);
        s.out.flush();
        auto tag = protocol::nbt::Tag::compound();
        tag.set("Levels", protocol::nbt::Tag::int_(3));
        const auto block = protocol::ContentTables::for_protocol(s.bundle.protocol)->block_id("minecraft:chest").value();
        std::vector<Bytes> expected{s.wire.block_entity_data({2, 0, 0}, 15, tag),
                                    s.wire.block_event({1, 0, 0}, 1, 7, block), s.wire.explosion({1.5, 0.5, 0.5})};
        require(s.packets(a) == expected, "actor excluded from own sound");
        expected.insert(expected.begin() + 1, s.wire.sound(sound, chest, 0.75f, 0));
        require(s.packets(b) == expected, "observer hears one sound with the recorded pitch");
    }
}
} // namespace

CIRCUIT_TEST("view distance resizes the client on a frozen clock and updates only its visible players") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Play s(version, 4);
        const auto a = s.join(1, "alice"), b = s.join(2, "bob");
        s.tick();
        require(s.sessions.position(b, {64.5, 0, 0.5}), "move to the first invisible column");
        s.tick();
        s.sessions.publish(*s.engine, s.out);
        s.out.flush();
        s.packets(a);
        s.packets(b);
        const auto tick = s.engine->time();
        const auto next = s.commands.next_admission();
        const std::vector<int> ids{s.id("set_chunk_cache_center"), s.id("set_chunk_cache_radius"),
                                   s.id("chunk_batch_finished"), s.id("add_entity"), s.id("remove_entities")};
        auto resize = [&](int radius) {
            s.network.receive(a, s.play("client_information").string("en_us").i8(static_cast<std::int8_t>(radius))
                                  .varint(0).boolean(true).u8(127).varint(1).boolean(false).boolean(false).varint(0).take());
            s.take();
            for (int i = 0; i < 3; ++i) s.sessions.publish(*s.engine, s.out);
            s.out.flush();
            require(s.packets(b, ids).empty() && s.engine->time() == tick && s.commands.next_admission() == next,
                    "the other observer and loading tickets stay unchanged");
            return s.packets(a, ids);
        };
        for (int number : {3, 4}) {
            const auto more = resize(4);
            require(more.size() == 4 && more[0] == s.wire.chunk_batch_finished(32) &&
                    more[2] == s.wire.chunk_batch_finished(32) && more[3] == s.wire.chunk_batch_finished(4),
                    "68 new columns without a center or distance notice");
            auto packet = protocol::open_packet(more[1]).value();
            require(packet.id == s.id("add_entity") && packet.fields.varint() == number, "join after first new batch");
            require(resize(127).empty(), "same effective distance");
            require(resize(-1) == std::vector<Bytes>{s.wire.remove_entities({number})}, "retire the hidden player");
        }
    }
}
