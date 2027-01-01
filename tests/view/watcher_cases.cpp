// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/watchers.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include "probe.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cstdlib>

namespace {
using namespace circuit;
using namespace circuit::test;
using net::ConnId;
using net::Frame;
using Ids = std::vector<ConnId>;
constexpr auto level = DimensionId::overworld;
constexpr ChunkKey origin{level, {}}, east{level, {1, 0}};
constexpr ConnId a{0, 7, 1}, b{1, 7, 1};

struct Recording final : net::Outbox {
    std::map<ConnId, std::vector<Frame>> sent;
    std::size_t shares{};

    void send(ConnId to, std::span<const std::byte> packet) override {
        send(to, std::make_shared<const net::Bytes>(protocol::encode_frame(packet, 256)));
    }
    void send(ConnId to, const Frame& frame) override { sent[to].push_back(frame); }
    void send(std::span<const ConnId> to, const Frame& frame) override {
        for (auto id : to) send(id, frame);
    }
    Frame share(std::span<const std::byte> packet) override {
        ++shares;
        return std::make_shared<const net::Bytes>(protocol::encode_frame(packet, 256));
    }
    void kick(ConnId, std::string_view) override { throw std::logic_error("unexpected kick"); }
    void flush() override { throw std::logic_error("only the service loop flushes"); }

    net::Bytes packet(ConnId id, std::size_t i) const {
        protocol::FrameDecoder decoder;
        decoder.set_compression(256);
        decoder.feed(*sent.at(id).at(i)).value();
        auto bytes = decoder.next().value().value();
        require(!decoder.buffered(), "one complete frame per packet");
        return bytes;
    }
};

class SlowPeer final : public net::Peer {
public:
    explicit SlowPeer(int protocol) : protocol_(protocol) {}
    ConnId id() const override { return a; }
    int protocol() const override { return protocol_; }
    bool closed() const override { return false; }
    std::size_t queued_bytes() const override { return queued; }
    std::size_t queued{};

private:
    int protocol_;
};

ChunkPos read_chunk(const net::Bytes& bytes, int protocol) {
    protocol::Reader in(bytes);
    require(in.varint() == (protocol == 769 ? 0x28 : 0x27), "chunk packet");
    return {in.i32().value(), in.i32().value()};
}
} // namespace

CIRCUIT_TEST("chunk watchers share frames while preserving each recipient's nearest batches") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 4)}));
        view::ChunkWatchers view(bundle);
        server::Wire wire(bundle.protocol);
        require(view.join(std::make_shared<MemoryPeer>(b, bundle.protocol), east, 3) &&
                view.join(std::make_shared<MemoryPeer>(a, bundle.protocol), origin, 3), "same slot on two reactors");

        std::map<ConnId, std::set<ChunkPos>> seen;
        bool first = true;
        for (int n : {32, 32, 17}) {
            Recording out;
            view.publish(*engine, out);
            std::map<ChunkPos, Frame> frames;
            for (auto id : {a, b}) {
                const auto center = (id == a ? origin : east).pos;
                std::size_t i = 0;
                if (first) require(out.packet(id, i++) == wire.chunk_center(center.x, center.z), "center before first batch");
                require(out.packet(id, i++) == wire.chunk_batch_start(), "begin batch");
                std::pair<int, int> prior{};
                for (int j = 0; j < n; ++j, ++i) {
                    const auto pos = read_chunk(out.packet(id, i), bundle.protocol);
                    const auto rank = std::pair{chebyshev_distance(pos, center), std::abs(pos.x - center.x) + std::abs(pos.z - center.z)};
                    require(rank.first <= 4 && prior <= rank && seen[id].insert(pos).second, "ordered distinct visible chunks");
                    if (!j && first) require(pos == center, "each recipient starts at its own center");
                    prior = rank;
                    auto [it, fresh] = frames.emplace(pos, out.sent.at(id)[i]);
                    require(fresh || it->second == out.sent.at(id)[i], "one immutable frame per shared column");
                }
                require(out.packet(id, i++) == wire.chunk_batch_finished(n) && i == out.sent.at(id).size(), "actual count");
            }
            require(out.shares == frames.size() && (n == 17 || out.shares < 64), "encode once per column in each round");
            first = false;
        }
        require(seen[a].size() == 81 && seen[b].size() == 81, "all measured radius-three columns");
        Recording out;
        view.publish(*engine, out);
        require(out.sent.empty(), "frozen service loops continue batches without duplicating them");
        const auto generation = engine->column(origin).value().generation;
        require(view.watchers(origin, generation) == Ids{a, b}, "both viewers indexed in connection order");
        view.leave(b);
        require(view.watchers(origin, generation) == Ids{a}, "one viewer remains");
    }
}

CIRCUIT_TEST("chunk watchers retain one ring and isolate dimensions under back pressure") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 1), ticket(2, {}, 0)}, [](auto i) { return level_order[i]; }));
        constexpr ChunkKey nether{DimensionId::the_nether, {}};
        const auto generation = engine->column(origin).value().generation;
        const auto other = engine->column(nether).value().generation;
        auto slow = std::make_shared<SlowPeer>(bundle.protocol);
        slow->queued = 11;
        server::Wire wire(bundle.protocol);
        view::ChunkWatchers view(bundle, 10);
        view.join(slow, origin, 0);
        view.join(std::make_shared<MemoryPeer>(b, bundle.protocol), nether, 0);
        Recording out;
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 1 && out.packet(a, 0) == wire.chunk_center(0, 0) &&
                view.watchers(origin, generation).empty() && view.watchers(nether, other) == Ids{b}, "defer only the slow peer");
        slow->queued = 10;
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 4 && view.watchers(origin, generation) == Ids{a}, "resume without a second center");
        view.move(a, east, 0);
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 8 && view.watchers(origin, generation) == Ids{a}, "retain adjacent sent column");
        slow->queued = 11;
        view.move(a, {level, {2, 0}}, 0);
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 10 && out.packet(a, 8) == wire.chunk_center(2, 0) &&
                out.packet(a, 9) == wire.forget_chunk(0, 0) && view.watchers(origin, generation).empty(), "forget even under pressure");
        slow->queued = 0;
        view.move(a, nether, 0);
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 14 && out.packet(a, 10) == wire.chunk_center(0, 0) &&
                view.watchers(east, engine->column(east).value().generation).empty() && view.watchers(nether, other) == Ids{a, b},
                "respawn resets the old view without old-world forgets");
    }
}

CIRCUIT_TEST("chunk watchers route delayed light only to existing watchers and restart on reload") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        constexpr ChunkKey neighbor{level, {-1, -1}};
        constexpr BlockPos emitter{-17, 0, -8};
        view::ChunkWatchers view(bundle);
        server::Wire wire(bundle.protocol);
        Recording out;
        view.join(std::make_shared<MemoryPeer>(a, bundle.protocol), neighbor, 0);
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 1 && !out.shares, "no batch for absent columns");
        engine->advance(admit({ticket(1, chunk_of(emitter), 0)}));
        view.publish(*engine, out);
        const auto first = engine->column(neighbor).value().generation;
        require(view.watchers(neighbor, first) == Ids{a}, "load wakes a waiting observer");
        const auto plain = out.packet(a, 2);
        engine->advance(admit({place(emitter, registry_block("glowstone"))}));
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 4, "no light before propagation");
        engine->advance({});
        view.join(std::make_shared<MemoryPeer>(b, bundle.protocol), neighbor, 0);
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 5 && protocol::open_packet(out.packet(a, 4)).value().id == (bundle.protocol == 769 ? 0x2b : 0x2a),
                "the old observer gets a light delta");
        require(out.sent.at(b).size() == 4 && out.packet(b, 2) != plain && read_chunk(out.packet(b, 2), bundle.protocol) == neighbor.pos,
                "the newcomer gets current light in its chunk only");
        engine->advance(admit({RemoveTicket{1}}));
        view.publish(*engine, out);
        require(view.watchers(neighbor, first).empty() && out.packet(a, 5) == wire.forget_chunk(-1, -1) &&
                out.packet(b, 4) == wire.forget_chunk(-1, -1), "unload detaches both observers");
        engine->advance(admit({ticket(2, chunk_of(emitter), 0)}));
        view.publish(*engine, out);
        require(view.watchers(neighbor, first).empty() && view.watchers(neighbor, first + 1) == Ids{a, b} &&
                out.packet(a, 7) == plain && out.sent.at(a)[7] == out.sent.at(b)[6], "share a fresh initial chunk after reload");
        engine->advance({});
        view.publish(*engine, out);
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 10 && out.sent.at(b).size() == 9 && out.packet(a, 9) == out.packet(a, 4) &&
                out.sent.at(a)[9] == out.sent.at(b)[8], "share the propagated light once even on a paused clock");
        view.leave(a);
        engine->advance(admit({place(emitter, blocks::air())}));
        view.publish(*engine, out);
        engine->advance({});
        view.publish(*engine, out);
        require(out.sent.at(a).size() == 10 && out.sent.at(b).size() == 10 && out.packet(b, 9) != out.packet(b, 8),
                "detaching one observer preserves the remaining light baseline");
    }
}

CIRCUIT_TEST("only viewers at the margin of their view are told of changed light") {
    for (const auto& [release, protocol] : {std::pair{"1.21.4", 769}, {"1.21.8", 772}}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(std::string("java-") + release);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 11)}));
        view::ChunkWatchers view(bundle, std::numeric_limits<std::size_t>::max(), nullptr, view::ChunkProjection::current);
        const auto viewer = [](int distance) { return ConnId{0, static_cast<std::uint32_t>(distance), 1}; };
        for (int distance = 2; distance <= 8; ++distance)
            view.join(std::make_shared<MemoryPeer>(viewer(distance), protocol), origin, static_cast<std::uint8_t>(distance));
        for (int i = 0; i < 20; ++i) {
            Recording out;
            view.publish(*engine, out);
        }
        std::vector<CommandBody> lamps;
        for (int x = -10; x <= 10; ++x)
            for (int z = -10; z <= 10; ++z) lamps.push_back(place({16 * x + 8, 4, 16 * z + 8}, registry_block("glowstone")));
        engine->advance(admit(lamps));
        std::map<int, std::set<ChunkPos>> told;
        for (int i = 0; i < 3; ++i) {
            Recording out;
            view.publish(*engine, out);
            for (int distance = 2; distance <= 8; ++distance) {
                if (!out.sent.contains(viewer(distance))) continue;
                for (std::size_t n = 0; n < out.sent.at(viewer(distance)).size(); ++n) {
                    const auto bytes = out.packet(viewer(distance), n);
                    protocol::Reader in(bytes);
                    require(in.varint() == (protocol == 769 ? 0x2b : 0x2a), "only light");
                    const auto x = in.varint().value();
                    told[distance].insert({x, in.varint().value()});
                }
            }
            engine->advance({});
        }
        replay_probe("seen/margin", release, [&](const std::string& scene, const auth::Json& value) -> std::string {
            const int distance = scene.back() - '0', reach = distance + 2;
            for (int z = -reach; z <= reach; ++z)
                for (int x = -reach; x <= reach; ++x) {
                    const bool official = value.items()[static_cast<std::size_t>(z + reach)].as_string()[static_cast<std::size_t>(x + reach)] == 'L';
                    if (official != told.at(distance).contains({x, z})) return std::format("column {} {}", x, z);
                }
            return {};
        });
    }
}

CIRCUIT_TEST("chunk watchers reject stale subscriptions and late delivery on a reused slot") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 0)}));
        MemoryNetwork network;
        MemoryOutbox out(network);
        auto connect = [&] {
            auto peer = network.connect(bundle.protocol);
            net::JoinRequest login;
            login.peer = peer;
            network.admit(std::move(login));
            return peer;
        };
        view::ChunkWatchers view(bundle);
        require(!view.join(std::make_shared<MemoryPeer>(a, 0), origin, 0), "protocol mismatch");
        auto old = connect();
        const auto first = old->id();
        require(view.join(old, origin, 0), "first join");
        view.publish(*engine, out);
        network.leave(first);
        auto peer = connect();
        const auto next = peer->id();
        require(next.slot == first.slot && next.generation > first.generation && view.join(peer, east, 0), "reuse before old leave");
        view.move(first, origin, 1);
        view.leave(first);
        require(!view.join(old, origin, 0) && !view.join(peer, origin, 0), "old and duplicate joins ignored");
        view.publish(*engine, out);
        require(out.pending() == 8 && view.watchers(origin, engine->column(origin).value().generation).empty() &&
                view.watchers(east, engine->column(east).value().generation) == Ids{next}, "only the replacement is indexed");
        out.flush();
        require(network.delivered(first).frames.empty() && network.delivered(next).frames.size() == 4 &&
                network.delivered(next).frames.front() == protocol::encode_frame(server::Wire(bundle.protocol).chunk_center(1, 0), 256),
                "delayed frames for the old generation never reach the replacement");
        view.leave(next);
        require(!view.join(peer, east, 0) && view.watchers(east, engine->column(east).value().generation).empty(), "retired ID stays retired");
    }
}

CIRCUIT_TEST("chunk watchers drop abandoned waits and preserve unchanged generations on ticket changes") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        view::ChunkWatchers view(bundle);
        Recording out;
        view.join(std::make_shared<MemoryPeer>(a, bundle.protocol), origin, 0);
        view.join(std::make_shared<MemoryPeer>(b, bundle.protocol), origin, 0);
        view.publish(*engine, out);
        view.leave(a);
        view.move(b, east, 0);
        view.publish(*engine, out);
        engine->advance(admit({ticket(1, {}, 0)}));
        view.publish(*engine, out);
        const auto generation = engine->column(east).value().generation;
        require(out.sent.at(a).size() == 1 && out.sent.at(b).size() == 5 && view.watchers(east, generation) == Ids{b} &&
                view.watchers(origin, engine->column(origin).value().generation).empty(), "only the current wait wakes up");
        engine->advance(admit({ticket(2, east.pos, 0)}));
        require(std::ranges::find(engine->changes().chunks, std::pair{level, east.pos}) != engine->changes().chunks.end() &&
                engine->column(east).value().generation == generation, "the level changed without unloading");
        view.publish(*engine, out);
        require(out.sent.at(b).size() == 5 && view.watchers(east, generation) == Ids{b}, "no duplicate chunk or forget");
        view.move(b, east, 1);
        view.publish(*engine, out);
        server::Wire wire(bundle.protocol);
        require(out.packet(b, 5) == wire.chunk_batch_start() && out.packet(b, 14) == wire.chunk_batch_finished(8),
                "expanding at the same center sends only missing chunks");
    }
}

CIRCUIT_TEST("view distance cancels stale batches under pressure and keeps other subscribers current") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 1);
        auto slow = std::make_shared<SlowPeer>(bundle.protocol);
        view::ChunkWatchers view(bundle, 10);
        server::Wire wire(bundle.protocol);
        view.join(slow, origin, 4);
        view.join(std::make_shared<MemoryPeer>(b, bundle.protocol), origin, 4);
        Recording cold;
        view.publish(*engine, cold);
        require(cold.sent.at(a).size() == 1 && cold.sent.at(b).size() == 1, "wait for a real generation");
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 4)}));
        Recording first;
        const auto delivered = view.publish(*engine, first).delivered;
        require(delivered.size() == 32 && first.shares == 32, "share the first 32 columns after load");
        std::set<ChunkPos> retained, expired;
        for (const auto& [key, viewers] : delivered) {
            require(viewers == std::set<ConnId>{a, b}, "identical first batch");
            (key.pos.x < -2 ? expired : retained).insert(key.pos);
        }
        slow->queued = 11;
        view.move(a, east, 2);
        view.move(b, origin, 2);
        Recording pending;
        const auto tail = view.publish(*engine, pending).delivered;
        require(tail.size() == 17 && !expired.empty() && pending.packet(a, 0) == wire.chunk_center(1, 0) &&
                pending.sent.at(a).size() == 1 + expired.size(), "only center and expired columns under pressure");
        std::size_t i = 1;
        for (auto pos : expired)
            require(pending.packet(a, i++) == wire.forget_chunk(pos.x, pos.z) && view.watchers({level, pos}) == Ids{b},
                    "unload only columns actually sent to this client");
        view.move(a, origin, 2);
        slow->queued = 0;
        Recording back;
        const auto missing = view.publish(*engine, back).delivered;
        require(missing.size() == 49 - retained.size() && back.packet(a, 0) == wire.chunk_center(0, 0) &&
                !back.sent.contains(b), "resume on the current footprint");
        for (int x = -3; x <= 3; ++x)
            for (int z = -3; z <= 3; ++z)
                require(view.watchers({level, {x, z}}) == Ids{a, b} &&
                        missing.contains({level, {x, z}}) != retained.contains({x, z}), "exact resumed set");
        Recording idle;
        view.publish(*engine, idle);
        require(idle.sent.empty(), "no stale continuation from the abandoned radius");
    }
}

namespace {
std::vector<server::RegistryEntries> ordered_registries(const VersionBundle& bundle) {
    auto tables = *server::synced_registries(bundle.protocol);
    for (auto& r : tables)
        if (r.registry == "minecraft:worldgen/biome") std::ranges::sort(r.entries);
    return tables;
}
} // namespace

CIRCUIT_TEST("registry layouts share frames only within a layout while retaining column metadata") {
    using net::RegistryLayout;
    constexpr ConnId c{2, 7, 1}, d{3, 7, 1}, replacement{0, 7, 2};
    constexpr BlockPos beacon{7, 1, 5};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        const auto tables = ordered_registries(bundle);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 1)}));
        engine->advance(admit({place(beacon, blocks::beacon()), SpawnItem{{2, 4, 2}, {}, {items::stone, 1}}}));
        for (bool reverse : {false, true}) {
            const auto first = reverse ? RegistryLayout::minimal : RegistryLayout::standard;
            const auto second = reverse ? RegistryLayout::standard : RegistryLayout::minimal;
            view::ChunkWatchers watchers(bundle, 100, &tables);
            view::ChunkView reference(bundle, &tables);
            const auto add = [&](ConnId id, ChunkKey key, RegistryLayout layout) {
                return watchers.join(std::make_shared<MemoryPeer>(id, bundle.protocol), key, 0, nullptr, layout);
            };
            require(add(a, origin, first) && add(b, origin, second) && add(c, origin, first) && add(d, origin, second),
                    "two observers per layout");
            Recording out;
            const auto batch = watchers.publish(*engine, out);
            require(out.shares == 2 && out.sent.at(a).at(2) == out.sent.at(c).at(2) && out.sent.at(b).at(2) == out.sent.at(d).at(2) &&
                    out.sent.at(a).at(2) != out.sent.at(b).at(2) && out.packet(a, 2) != out.packet(b, 2),
                    "one immutable frame for each registry layout");
            require(batch.delivered.at(origin) == std::set{a, b, c, d} && batch.beacons.size() == 1 &&
                    batch.beacons.at(origin).size() == 1 && batch.beacons.at(origin).front().first == beacon,
                    "one set of beacon updates for the whole column");
            for (auto id : {a, b, c, d}) {
                const auto layout = (id == a || id == c) ? first : second;
                require(out.packet(id, 2) == reference.chunk(*engine, origin, layout).value().bytes &&
                        batch.introduced.at(id) == std::set{EntityId{1}}, "same entity snapshot for every recipient");
            }

            watchers.resend(a);
            watchers.resend(b);
            Recording resend;
            watchers.publish(*engine, resend);
            require(resend.sent.size() == 2 && resend.shares == 2 && resend.packet(a, 2) == out.packet(a, 2) &&
                    resend.packet(b, 2) == out.packet(b, 2), "resend retains each layout");
            watchers.move(a, east, 0);
            watchers.move(b, east, 0);
            Recording moved;
            watchers.publish(*engine, moved);
            require(moved.packet(a, 2) == reference.chunk(*engine, east, first).value().bytes &&
                    moved.packet(b, 2) == reference.chunk(*engine, east, second).value().bytes, "movement retains each layout");

            require(!add(replacement, east, static_cast<RegistryLayout>(255)) && watchers.watching(a, east) &&
                    add(replacement, east, second) && !add(a, origin, first), "only a valid newer generation replaces a viewer");
            watchers.leave(a);
            watchers.resend(b);
            Recording reused;
            watchers.publish(*engine, reused);
            require(reused.sent.size() == 2 && reused.shares == 1 && reused.sent.at(replacement).at(2) == reused.sent.at(b).at(2) &&
                    reused.packet(replacement, 2) == moved.packet(b, 2), "only the new layout survives slot reuse");
        }
    }
}

CIRCUIT_TEST("registry layouts keep one light baseline through back pressure and a column reload") {
    using net::RegistryLayout;
    constexpr ChunkKey neighbor{level, {-1, -1}};
    constexpr BlockPos emitter{-17, 0, -8};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        const auto tables = ordered_registries(bundle);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        view::ChunkWatchers watchers(bundle, 10, &tables);
        server::Wire wire(bundle.protocol);
        auto slow = std::make_shared<SlowPeer>(bundle.protocol);
        slow->queued = 11;
        require(watchers.join(slow, neighbor, 0) && watchers.join(std::make_shared<MemoryPeer>(b, bundle.protocol),
                neighbor, 0, nullptr, RegistryLayout::minimal), "one slow and one minimal observer");
        Recording out;
        watchers.publish(*engine, out);
        engine->advance(admit({ticket(1, chunk_of(emitter), 0)}));
        watchers.publish(*engine, out);
        const auto generation = engine->column(neighbor).value().generation;
        require(watchers.watchers(neighbor, generation) == Ids{b} && out.shares == 1, "only one delivery so far");
        slow->queued = 0;
        engine->advance(admit({place(emitter, registry_block("glowstone"))}));
        watchers.publish(*engine, out);
        require(out.shares == 2 && out.packet(a, 2) != out.packet(b, 2) &&
                watchers.watchers(neighbor, generation) == Ids{a, b}, "independent layout on resumed delivery");
        engine->advance({});
        watchers.publish(*engine, out);
        require(out.shares == 3 && out.sent.at(a).at(4) == out.sent.at(b).at(4) &&
                protocol::open_packet(out.packet(a, 4)).value().id == (bundle.protocol == 769 ? 0x2b : 0x2a),
                "both layouts receive the same pending light delta");

        engine->advance(admit({RemoveTicket{1}}));
        watchers.publish(*engine, out);
        require(watchers.watchers(neighbor, generation).empty() && out.packet(a, 5) == wire.forget_chunk(-1, -1) &&
                out.packet(b, 5) == out.packet(a, 5), "both subscriptions are retired on unload");
        engine->advance(admit({ticket(2, chunk_of(emitter), 0)}));
        watchers.publish(*engine, out);
        require(watchers.watchers(neighbor, generation + 1) == Ids{a, b} && out.shares == 5 &&
                out.packet(a, 7) == out.packet(a, 2) && out.packet(b, 7) == out.packet(b, 2),
                "a fresh generation is encoded for both layouts");
        engine->advance({});
        watchers.publish(*engine, out);
        watchers.publish(*engine, out);
        require(out.shares == 6 && out.sent.at(a).size() == 10 && out.sent.at(b).size() == 10 &&
                out.sent.at(a).at(9) == out.sent.at(b).at(9) && out.packet(a, 9) == out.packet(a, 4),
                "one light frame after reload, no duplicate while paused");
        watchers.leave(a);
        engine->advance(admit({place(emitter, blocks::air())}));
        watchers.publish(*engine, out);
        engine->advance({});
        watchers.publish(*engine, out);
        require(out.shares == 7 && out.sent.at(a).size() == 10 && out.sent.at(b).size() == 11,
                "leaving one layout preserves the other's baseline");
    }
}

CIRCUIT_TEST("first-generation batches rank only missing columns after clipping and retain one sent ring") {
    constexpr int edge = world_border / 16;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 8), ticket(2, {3 - edge, 0}, 1)}));
        view::ChunkWatchers watchers(bundle, 100, nullptr, view::ChunkProjection::first_generation);
        const server::Wire wire(bundle.protocol);
        require(watchers.join(std::make_shared<MemoryPeer>(a, bundle.protocol), origin, 6), "join");
        std::set<ChunkPos> seen;
        std::optional<ChunkPos> previous;
        const auto check = [&](ChunkPos center, std::uint8_t radius) {
            watchers.move(a, {level, center}, radius);
            std::vector<ChunkPos> lost;
            for (const auto pos : seen)
                if (chebyshev_distance(pos, center) > radius + 1) lost.push_back(pos);
            for (const auto pos : lost) seen.erase(pos);

            // Work in absolute coordinates, in the original traversal order.
            std::set<ChunkPos> remaining;
            for (int x = std::max(-edge, center.x - radius); x <= std::min(edge - 1, center.x + radius); ++x)
                for (int z = center.z - radius; z <= center.z + radius; ++z)
                    if (!seen.contains({x, z})) remaining.insert({x, z});

            bool first = true;
            do {
                std::vector<ChunkPos> wanted(remaining.begin(), remaining.end());
                std::ranges::sort(wanted, {}, [&](ChunkPos p) {
                    const int dx = std::abs(p.x - center.x), dz = std::abs(p.z - center.z);
                    return std::pair{std::max(dx, dz), dx + dz};
                });
                if (wanted.size() > 32) wanted.resize(32);
                Recording out;
                watchers.publish(*engine, out);
                std::size_t i = 0;
                if (first && previous != center)
                    require(out.packet(a, i++) == wire.chunk_center(center.x, center.z), "one center on movement");
                if (first)
                    for (const auto pos : lost)
                        require(out.packet(a, i++) == wire.forget_chunk(pos.x, pos.z), "retire before delivery");
                if (!wanted.empty()) {
                    require(out.packet(a, i++) == wire.chunk_batch_start(), "start batch");
                    for (const auto pos : wanted) {
                        require(read_chunk(out.packet(a, i++), bundle.protocol) == pos && seen.insert(pos).second,
                                "original order including equal-distance ties");
                        remaining.erase(pos);
                    }
                    require(out.packet(a, i++) == wire.chunk_batch_finished(static_cast<int>(wanted.size())), "end batch");
                }
                require(out.sent[a].size() == i, "exact number of frames");
                first = false;
            } while (!remaining.empty());
            previous = center;
            Recording done;
            watchers.publish(*engine, done);
            require(done.sent.empty(), "no repeated batch on a frozen clock");
        };
        check({}, 6);
        require(seen.size() == 169, "first-generation view six");
        check({1, 0}, 6);
        check({3, 0}, 6);
        check({}, 6);
        check({}, 2);
        check({}, 0);
        check({}, 1);
        check({1 - edge, 0}, 3);
        require(seen.size() == 35, "five by seven columns at the west border");
        check({}, 2);
        require(seen.size() == 25, "fresh radius two after the return");
        check({}, 10);
        require(seen.size() == 441, "fill a larger square across many batch boundaries");
    }
}

CIRCUIT_TEST("first-generation projection isolates stalled cameras and resets a recycled connection") {
    using net::RegistryLayout;
    constexpr ConnId replacement{0, 7, 2};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 4)}));
        auto slow = std::make_shared<SlowPeer>(bundle.protocol);
        view::ChunkWatchers watchers(bundle, 10, nullptr, view::ChunkProjection::first_generation);
        const server::Wire wire(bundle.protocol);
        require(watchers.join(slow, origin, 3) &&
                watchers.join(std::make_shared<MemoryPeer>(b, bundle.protocol), origin, 3, nullptr, RegistryLayout::minimal),
                "both recordings start at the same center");
        Recording first;
        watchers.publish(*engine, first);
        require(first.shares == 32 && first.packet(a, 34) == wire.chunk_batch_finished(32) &&
                first.sent.at(a).at(2) == first.sent.at(b).at(2), "one shared frame for the original layout");

        slow->queued = 11;
        watchers.move(a, {level, {4, 0}}, 2);
        Recording blocked;
        const auto changes = watchers.publish(*engine, blocked);
        require(blocked.packet(a, 0) == wire.chunk_center(4, 0) && watchers.watchers(origin) == Ids{b} &&
                watchers.watchers(east) == Ids{a, b}, "retire outside the sent margin while blocked");
        require(changes.delivered.size() == 17 && blocked.sent.at(b).size() == 19 &&
                blocked.packet(b, 18) == wire.chunk_batch_finished(17), "the other camera finishes its second batch");
        for (const auto& [_, ids] : changes.delivered) require(ids == std::set{b}, "no delivery to the stalled peer");

        slow->queued = 10;
        watchers.move(a, origin, 2);
        Recording resumed;
        watchers.publish(*engine, resumed);
        require(resumed.packet(a, 0) == wire.chunk_center(0, 0) && !resumed.sent.contains(b),
                "resume at the new center only");
        for (int x = -2; x <= 2; ++x)
            for (int z = -2; z <= 2; ++z)
                require(watchers.watchers({level, {x, z}}) == Ids{a, b}, "both see the inner square");

        auto peer = std::make_shared<MemoryPeer>(replacement, bundle.protocol);
        require(!watchers.join(peer, origin, 2, nullptr, static_cast<RegistryLayout>(99)) &&
                watchers.watching(a, origin) && watchers.join(peer, origin, 2), "validate before replacing a subscriber");
        watchers.leave(a);
        Recording fresh;
        watchers.publish(*engine, fresh);
        require(fresh.sent.size() == 1 && fresh.sent.at(replacement).size() == 28 &&
                fresh.packet(replacement, 2) == first.packet(a, 2) && fresh.packet(replacement, 27) == wire.chunk_batch_finished(25),
                "a fresh square with the original biome encoding");
    }
}

CIRCUIT_TEST("flat biomes survive pending delivery, dimension changes, back pressure and reload") {
    using net::RegistryLayout;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 41);
        Admissions admit;
        const server::Wire wire(bundle.protocol);
        view::ChunkView plain(bundle), desert(bundle, nullptr, "minecraft:desert");
        view::ChunkWatchers watchers(bundle, 10, nullptr, view::ChunkProjection::current, "minecraft:desert");
        auto slow = std::make_shared<SlowPeer>(bundle.protocol);
        auto peer = std::make_shared<MemoryPeer>(b, bundle.protocol);
        Recording pending;
        require(!watchers.join(slow, origin, 0, &pending, RegistryLayout::minimal) && pending.sent.empty(),
                "no center or slot reservation on an incompatible layout");
        require(watchers.join(slow, origin, 0) && watchers.join(peer, origin, 0), "same slot can still join");
        watchers.publish(*engine, pending);
        require(pending.sent.at(a).size() == 1 && pending.sent.at(b).size() == 1 && !pending.shares &&
                watchers.watchers(origin).empty(), "no authority over a missing column");

        engine->advance(admit({ticket(1, {}, 0), ticket(2, {}, 0), ticket(3, {}, 0)}, [](auto i) { return level_order[i]; }));
        const auto generation = engine->column(origin).value().generation;
        const auto expected = desert.chunk(*engine, origin).value().bytes;
        Recording ready;
        watchers.publish(*engine, ready);
        require(expected != plain.chunk(*engine, origin).value().bytes && ready.shares == 1 &&
                ready.sent.at(a).at(1) == ready.sent.at(b).at(1) && ready.packet(a, 1) == expected &&
                watchers.watchers(origin, generation) == Ids{a, b}, "one shared all-air desert frame on materialization");
        auto replacement = std::make_shared<MemoryPeer>(ConnId{a.reactor, a.slot, a.generation + 1}, bundle.protocol);
        Recording rejected;
        require(!watchers.join(replacement, east, 0, &rejected, RegistryLayout::minimal) && rejected.sent.empty() &&
                watchers.watchers(origin, generation) == Ids{a, b}, "an incompatible replacement leaves existing subscriptions intact");

        for (auto dimension : {DimensionId::the_nether, DimensionId::the_end}) {
            const ChunkKey target{dimension, {}};
            watchers.move(a, target, 0);
            watchers.resend(b);
            Recording crossed;
            watchers.publish(*engine, crossed);
            require(crossed.shares == 2 && crossed.packet(a, 2) == plain.chunk(*engine, target).value().bytes &&
                    crossed.packet(b, 2) == expected && watchers.watchers(target) == Ids{a} &&
                    watchers.watchers(origin, generation) == Ids{b}, "same coordinates, different dimensional projections");
        }

        slow->queued = 11;
        watchers.move(a, origin, 0);
        Recording deferred;
        watchers.publish(*engine, deferred);
        require(deferred.sent.at(a).size() == 1 && deferred.packet(a, 0) == wire.chunk_center(0, 0) &&
                watchers.watchers(origin) == Ids{b}, "wait for capacity after returning to the overworld");
        slow->queued = 0;
        watchers.resend(b);
        Recording resumed;
        watchers.publish(*engine, resumed);
        require(resumed.shares == 1 && resumed.sent.at(a).at(1) == resumed.sent.at(b).at(2) &&
                resumed.packet(a, 1) == expected, "return and resend share the correct overworld frame");

        engine->advance(admit({RemoveTicket{1}}));
        Recording retired;
        watchers.publish(*engine, retired);
        require(watchers.watchers(origin).empty() && retired.packet(a, 0) == wire.forget_chunk(0, 0) &&
                retired.packet(a, 0) == retired.packet(b, 0), "retire the old overworld generation for both clients");
        engine->advance(admit({ticket(4, {}, 0)}));
        Recording loaded;
        watchers.publish(*engine, loaded);
        require(watchers.watchers(origin, generation + 1) == Ids{a, b} && loaded.shares == 1 &&
                loaded.sent.at(a).at(1) == loaded.sent.at(b).at(1) && loaded.sent.at(a).at(1) != ready.sent.at(a).at(1) &&
                loaded.packet(a, 1) == expected, "a new generation produces a fresh desert frame");
    }
}

// Recorded on both official servers (hud, chunk batches).
CIRCUIT_TEST("paced chunk watchers follow the reported rate and the limit on unanswered batches") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        auto engine = make_engine(bundle, 1);
        Admissions admit;
        engine->advance(admit({ticket(1, {}, 9)}));
        server::Wire wire(bundle.protocol);
        // The chunks of one publication; 0 without a batch.
        const auto round = [&](view::ChunkWatchers& view) {
            Recording out;
            view.publish(*engine, out);
            if (!out.sent.contains(a)) return 0;
            const auto count = static_cast<int>(out.sent.at(a).size());
            for (int n = 1; n <= 64; ++n)
                if (out.packet(a, static_cast<std::size_t>(count - 1)) == wire.chunk_batch_finished(n)) return n;
            return 0;
        };
        const auto start = [&] {
            auto view = std::make_unique<view::ChunkWatchers>(bundle);
            view->pace();
            view->join(std::make_shared<MemoryPeer>(a, bundle.protocol), origin, 8);
            require(round(*view) == 9, "nine chunks first");
            return view;
        };
        {
            const auto view = start();
            for (int i = 0; i < 5; ++i) require(round(*view) == 0, "one batch until the first report");
            view->received(a, 25);
            int batches{};
            for (int i = 0; i < 4; ++i) batches += round(*view) == 25;
            require(batches == 4, "then without waiting for the next report");
        }
        for (const auto& [rate, chunks] : {std::pair{64.f, 64}, std::pair{1000.f, 64},
                                           std::pair{std::numeric_limits<float>::infinity(), 64}, std::pair{1.f, 1}, std::pair{.5f, 1},
                                           std::pair{0.f, 1}, std::pair{-3.f, 1}, std::pair{std::numeric_limits<float>::quiet_NaN(), 1}}) {
            const auto view = start();
            for (int i = 0; i < 3; ++i) {
                view->received(a, rate);
                require(round(*view) == chunks, "capped at 64 and never below one per report");
            }
        }
        {
            const auto view = start();
            view->received(a, 9);
            int batches{};
            for (int i = 0; i < 20; ++i) batches += round(*view) > 0;
            require(batches == 10, "ten unanswered batches");
            for (int i = 0; i < 30; ++i) view->received(a, 9);
            require(round(*view) == 9, "more reports than batches do no harm");
        }
    }
}
