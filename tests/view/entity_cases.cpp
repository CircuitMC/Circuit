// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/entities.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace {
using namespace circuit;
using namespace circuit::test;
using protocol::Bytes;
using net::ConnId;
using view::EntityView;
constexpr ConnId a{0, 1, 1}, b{0, 2, 1};
constexpr auto world = DimensionId::overworld;
constexpr EntityId first{0x100000004ULL};
constexpr entity::Uuid saved{0x1111222233334444ULL, 0x8555666677778888ULL};

Entity item(EntityId id, double x) {
    Entity e;
    e.id = id;
    e.uuid = {saved.high, saved.low + id.value - first.value};
    e.position = {x, 4, 0.5};
    e.item().stack = {items::stone, 3};
    return e;
}

EntityView::Camera camera(double x, std::uint32_t distance = 64, std::uint8_t radius = 0) {
    return {world, {x, 10, 0.5}, radius, distance};
}

// Drive the G12 boundary with explicit identities, including dormant
// entities and logical IDs above 32 bits. No format change in the engine.
struct Scene final : runtime::Engine {
    explicit Scene(const VersionBundle& bundle) : bundle(bundle) {}
    const VersionBundle& bundle;
    std::vector<Entity> entities;
    runtime::ChangeFeed feed;
    Tick tick{};
    mutable int reads{};

    void changed(std::initializer_list<EntityId> ids) {
        ++tick;
        feed.entities.clear();
        for (auto id : ids) feed.entities.emplace_back(world, id);
        reads = 0;
    }
    Tick time() const override { return tick; }
    runtime::Globals globals() const override { return {}; }
    const circuit::gameplay::MapData* map(std::int32_t) const override { return nullptr; }
    const runtime::ChangeFeed& changes() const override { return feed; }
    const std::vector<ChunkKey>& light_candidates() const override {
        static const std::vector<ChunkKey> none;
        return none;
    }
    std::optional<runtime::ColumnSnapshot> column(ChunkKey key) const override {
        runtime::ColumnSnapshot column;
        column.key = key;
        column.generation = 1;
        column.tick = tick;
        const auto shape = bundle.shape(key.dimension);
        column.min_y = shape.min_y;
        column.sections.resize(shape.sections());
        for (const auto& e : entities)
            if (key.dimension == world && !e.returns && chunk_of(block_of(e.position)) == key.pos) column.entities.push_back(e);
        return column;
    }
    std::optional<Entity> entity(DimensionId level, EntityId id) const override {
        ++reads;
        for (const auto& e : entities)
            if (level == world && e.id == id && !e.returns) return e;
        return std::nullopt;
    }
    // The view must stay on the published deltas and batch reads.
    void advance(const std::vector<Command>&) override { throw std::logic_error("advance"); }
    const std::vector<TraceRecord>& trace() const override { throw std::logic_error("trace"); }
    const std::vector<TraceRecord>& events() const override { throw std::logic_error("events"); }
    WorldDump dump() const override { throw std::logic_error("dump"); }
    const runtime::PersistenceChanges& persistence() const override { throw std::logic_error("persistence"); }
    Result<BlockState> block(DimensionId, BlockPos) const override { return BlockState{}; } // air, no items swim here
    std::optional<gameplay::Motion> piston_motion_at_start(DimensionId, BlockPos) const override { return std::nullopt; }
    Result<std::optional<BlockEntity>> block_entity(DimensionId, BlockPos) const override { throw std::logic_error("block entity"); }
    std::pair<std::uint8_t, std::uint8_t> light(DimensionId, BlockPos) const override { throw std::logic_error("light"); }
};

// Observe each recipient's decoded stream after the caller's flush.
struct Client {
    explicit Client(const VersionBundle& bundle) : wire(bundle.protocol) {}
    server::Wire wire;
    MemoryNetwork net;
    MemoryOutbox out{net};
    std::map<ConnId, std::size_t> read;

    std::shared_ptr<MemoryPeer> connect() {
        auto p = net.connect(wire.ids().protocol());
        net::JoinRequest login;
        login.peer = p;
        net.admit(std::move(login));
        return p;
    }
    std::vector<Bytes> take(ConnId id) {
        out.flush();
        const auto& packets = net.delivered(id).frames;
        std::vector<Bytes> result;
        auto& next = read[id];
        while (next < packets.size()) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(net.threshold());
            decoder.feed(packets[next++]).value();
            result.push_back(decoder.next().value().value());
            require(!decoder.buffered(), "single packet frame");
        }
        return result;
    }
    std::int32_t packet(std::string_view name) const {
        return wire.ids().id(protocol::State::play, protocol::Bound::clientbound, name);
    }
    void spawn(const Bytes& bytes, std::int32_t number, const Entity& e, protocol::Uuid uuid) const {
        protocol::Reader reader(bytes);
        const auto& tables = *protocol::ContentTables::for_protocol(wire.ids().protocol());
        const auto type = tables.entity_type(entity_type_name(e.kind, entity_payload(e)));
        require(reader.varint() == packet("add_entity") && reader.varint() == number && reader.uuid() == uuid &&
                reader.varint() == type.value(), "connection-local ID, UUID and type");
        require(reader.f64() == e.position.x && reader.f64() == e.position.y && reader.f64() == e.position.z, "current position");
    }
};
} // namespace

CIRCUIT_TEST("a restored floating item advertises gravity to each new observer and on distance reentry") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump state;
        state.entity_namespace = entity::Uuid{61, 2};
        state.next_entity_id = 1;
        auto engine = restore_engine(bundle, 41, state);
        Admissions admit;
        engine->advance(admit({AddTicket{1, {0, 0}, 0, TicketType::unknown, 33}}));
        engine->advance(admit({SpawnItem{{8.5, -55, 8.5}, {}, {items::stone, 3}, 32767, 12, true}}));
        storage::Checkpoint checkpoint{version, std::string(portal_rules), 41, engine->dump(), {}};
        auto& entries = checkpoint.state.level(world).entities;
        require(entries.size() == 1 && entries.front().item().command_summon, "one command item in the saved column");
        entries.front().item().no_gravity = true;
        auto restored = storage::decode_checkpoint(storage::encode_checkpoint(checkpoint)).value();
        require(restored == checkpoint, "the checkpoint preserved the item payload and UUID");
        // Reproduce a published snapshot independently of the simulation's
        // policy on admitting a new command or activating a restored record.
        Scene scene(bundle);
        scene.entities = std::move(restored.state.level(world).entities);
        const auto& e = scene.entities.front();
        const EntityView::Target target{world, e.id};
        require(e.item().no_gravity && e.uuid == entries.front().uuid, "the restored item retained its identity and flag");

        Client c(bundle);
        EntityView view(bundle, 128);
        const auto here = [](double x) { return EntityView::Camera{world, {x, -60, 8.5}, 0, 3}; };
        const auto metadata = [&](int id) {
            return protocol::Writer().varint(bundle.protocol == 769 ? 0x5d : 0x5c).varint(id)
                .u8(5).varint(8).boolean(true).u8(8).varint(7).varint(3).varint(1).varint(0).varint(0).u8(0xff).take();
        };
        const auto check = [&](const std::vector<Bytes>& packets, int number) {
            const Bytes delimiter{std::byte{0}};
            const bool explicit_speed = bundle.protocol == 769;
            require(packets.size() == (explicit_speed ? 9U : 8U) && packets[3] == c.wire.chunk_batch_finished(1) &&
                    packets[4] == delimiter && packets[6] == metadata(number) && packets.back() == delimiter,
                    "the column precedes the restored item bundle with a complete stack");
            c.spawn(packets[5], number, e, {e.uuid.high, e.uuid.low});
            if (explicit_speed)
                require(packets[7] == c.wire.entity_motion(number, e.velocity), "769 restores current velocity");
        };
        require(view.join(c.connect(), here(8.5)), "first camera");
        view.publish(scene, c.out);
        const auto initial = c.take(a);
        const auto id = view.network_id(a, target).value();
        check(initial, id);
        require(view.join(c.connect(), here(8.5)) && view.allocate(b) == id, "reserve a different number on the late connection");
        view.publish(scene, c.out);
        const auto late = c.take(b);
        require(c.take(a).empty() && view.network_id(b, target) == id + 1,
                "late observer gets its own number without affecting Alice");
        check(late, id + 1);

        view.move(a, here(13.5));
        view.publish(scene, c.out);
        require(c.take(a) == std::vector<Bytes>{c.wire.remove_entities({id})} &&
                !view.resolve(a, id) && c.take(b).empty(), "only Alice lost sight of the item");
        view.move(a, here(8.5));
        view.publish(scene, c.out);
        require(c.take(a) == std::vector<Bytes>(initial.begin() + 4, initial.end()) && c.take(b).empty(),
                "the returning observer receives the same UUID, number, gravity flag and stack");
    }
}

CIRCUIT_TEST("entity view keeps per-connection IDs across distance changes within a watched column") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        Scene scene(bundle);
        constexpr EntityId second{first.value + 1};
        scene.entities = {item(first, 1.5), item(second, 9.5)};
        EntityView view(bundle, 50);
        Client c(bundle);
        view.join(c.connect(), camera(1.5, 0));
        view.join(c.connect(), camera(9.5, 0));
        view.publish(scene, c.out);
        const auto left = c.take(a), right = c.take(b);
        require(left.size() == 6 && right.size() == 6 && left[3] == c.wire.chunk_batch_finished(1), "chunk before spawn");
        c.spawn(left[4], 50, scene.entities[0], {saved.high, saved.low});
        c.spawn(right[4], 50, scene.entities[1], {saved.high, saved.low + 1});
        require(scene.reads == 2 && view.resolve(a, 50) == EntityView::Target{world, first} &&
                view.resolve(b, 50) == EntityView::Target{world, second}, "the same number can mean different logical IDs");
        require(!view.resolve(a, 1) && !view.network_id(a, {world, second}), "reserved and invisible IDs do not resolve");
        view.move(a, camera(5.5, 4));
        view.publish(scene, c.out);
        const auto more = c.take(a);
        require(more.size() == 2 && c.take(b).empty() && view.network_id(a, {world, second}) == 51, "inclusive radius boundary");
        view.move(a, camera(5.51, 4));
        view.publish(scene, c.out);
        require(c.take(a) == std::vector<Bytes>{c.wire.remove_entities({50})} && !view.resolve(a, 50), "hide beyond range");
        view.move(a, camera(5.5, 4));
        view.publish(scene, c.out);
        const auto again = c.take(a);
        require(again.size() == 2 && again[0] == left[4] && again[1] == left[5], "repeat full spawn and metadata on re-entry");
        scene.entities[1].item().stack.count = 1;
        scene.changed({second});
        view.publish(scene, c.out);
        const auto metadata = c.take(a), other = c.take(b);
        const auto stone = protocol::ContentTables::for_protocol(bundle.protocol)->item_id("minecraft:stone").value();
        require(metadata == std::vector<Bytes>{c.wire.item_metadata(51, {stone, 1, 0, {}})} &&
                other == std::vector<Bytes>{c.wire.item_metadata(50, {stone, 1, 0, {}})} && scene.reads == 1, "one read, distinct metadata IDs");
    }
}

CIRCUIT_TEST("a deferred pickup removal retains the old number across a same-tick reappearance") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        Scene scene(bundle);
        scene.entities = {item(first, 1.5)};
        EntityView view(bundle, 50);
        Client c(bundle);
        view.allocate_shared();
        view.join(c.connect(), camera(1.5));
        view.allocate_shared();
        view.join(c.connect(), camera(1.5));
        view.publish(scene, c.out);
        c.take(a);
        c.take(b);
        const EntityView::Target target{world, first};
        const auto old = view.retire(target, c.out, a);
        require(old == EntityView::Removal{a, 3} && !view.resolve(a, 3) && !view.resolve(b, 3) && c.take(a).empty() &&
                c.take(b) == std::vector<Bytes>{c.wire.remove_entities({3})}, "retire both mappings immediately");
        view.announce(world, scene.entities.front(), c.out);
        require(view.network_id(a, target) == 4 && view.network_id(b, target) == 4 && !view.resolve(a, old->second),
                "a new appearance cannot reuse the delayed number");
        view.leave(a);
        require(!view.retire(target, c.out, a), "a departed collector cannot acquire another deferred removal");
    }
}

CIRCUIT_TEST("entity view follows moves across disjoint and overlapping columns then retires a rekeyed ID") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        Scene scene(bundle);
        scene.entities = {item(first, -0.25)};
        EntityView view(bundle, 17);
        Client c(bundle);
        view.join(c.connect(), camera(-1));
        view.join(c.connect(), camera(1));
        const auto actor = c.connect();
        const auto wide = actor->id();
        view.join(actor, camera(1, 64, 1));
        view.publish(scene, c.out);
        require(c.take(a).size() == 6 && c.take(b).size() == 4 && c.take(wide).size() == 14, "first column membership");
        auto& e = scene.entities[0];
        e.position.x = 0.25;
        scene.changed({first});
        view.publish(scene, c.out);
        const auto incoming = c.take(b);
        require(incoming.size() == 2 && c.take(a) == std::vector<Bytes>{c.wire.remove_entities({17})} && !view.resolve(a, 17),
                "a cross-column move drops the old audience");
        c.spawn(incoming.front(), 17, e, {saved.high, saved.low});
        require(c.take(wide) == std::vector<Bytes>{c.wire.entity_position(17, e.position, 0, 0, false)} && scene.reads == 1,
                "a continuing viewer gets one movement and keeps the same number");
        e.id.value += 1;
        scene.changed({first, e.id});
        view.publish(scene, c.out);
        const auto rekeyed = c.take(b);
        require(rekeyed.size() == 3 && rekeyed.front() == c.wire.remove_entities({17}) && c.take(wide) == rekeyed &&
                c.take(a).empty() && !view.resolve(b, 17) && view.resolve(b, 18) == EntityView::Target{world, e.id},
                "remove old reference before new spawn");
        c.spawn(rekeyed[1], 18, e, {saved.high, saved.low});
        view.publish(scene, c.out);
        require(!c.out.pending() && scene.reads == 2, "a paused repeat skips all entity reads and updates");
    }
}

CIRCUIT_TEST("entity view hides unloaded and pending items and rejects the previous network ID on return") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        auto engine = make_engine(bundle, 7);
        Admissions admit;
        EntityView view(bundle, 200);
        Client c(bundle);
        view.join(c.connect(), camera(4.5));
        auto step = [&](std::vector<CommandBody> commands) {
            engine->advance(admit(std::move(commands)));
            view.publish(*engine, c.out);
            return c.take(a);
        };
        require(step({ticket(1, {}, 0)}).size() == 4, "empty initial column");
        const auto first_show = step({place({4, -1, 0}, blocks::stone()), SpawnItem{{4.5, 0, 0.5}, {}, {items::stone, 3}}});
        require(first_show.size() == 2 && view.resolve(a, 200) == EntityView::Target{world, {1}}, "new item");
        c.spawn(first_show.front(), 200, engine->entity(world, {1}).value(), {0x43697263756974ULL, 1});
        const auto gone = step({RemoveTicket{1}});
        require(gone.size() == 2 && gone.front() == c.wire.forget_chunk(0, 0) && gone.back() == c.wire.remove_entities({200}) &&
                !view.resolve(a, 200), "unloading hides the old logical entity");
        const auto pending = step({ticket(2, {}, 0)});
        require(pending.size() == 3 && !view.resolve(a, 201) && !engine->entity(world, {1}), "no spawn while awaiting return");
        const auto returned = step({});
        require(returned.size() >= 2 && !view.resolve(a, 200) && view.resolve(a, 201) == EntityView::Target{world, {2}},
                "new ID on the return tick");
        c.spawn(returned[returned.size() - 2], 201, engine->entity(world, {2}).value(), {0x43697263756974ULL, 2});
        require(step({RemoveEntity{{2}}}) == std::vector<Bytes>{c.wire.remove_entities({201})} && !view.resolve(a, 201), "true removal");
    }
}

CIRCUIT_TEST("entity view isolates slot reuse and does not recycle IDs after dimension changes") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        Scene scene(bundle);
        scene.entities = {item(first, 1), item({first.value + 1}, 10)};
        EntityView view(bundle, 4);
        Client c(bundle);
        auto old = c.connect();
        view.join(old, camera(1, 1));
        view.publish(scene, c.out);
        c.net.leave(a); // leave still waiting in the inbox, old frames still staged
        auto peer = c.connect();
        const auto next = peer->id();
        require(next.slot == a.slot && next.generation == 2 && view.join(peer, camera(10, 1)), "same-slot replacement");
        view.move(a, camera(1));
        view.leave(a);
        require(!view.join(old, camera(1)) && !view.resolve(a, 4), "old callbacks stay retired");
        view.publish(scene, c.out);
        require(c.take(a).empty() && c.take(next).size() == 6 && !view.network_id(a, {world, first}) &&
                view.resolve(next, 4) == EntityView::Target{world, scene.entities[1].id}, "no stale output or input");
        auto different = camera(10, 1);
        different.dimension = DimensionId::the_nether;
        view.move(next, different);
        view.publish(scene, c.out);
        require(c.take(next).size() == 4 && !view.resolve(next, 4), "no cross-dimension subscription");
        view.move(next, camera(10, 1));
        view.publish(scene, c.out);
        require(c.take(next).size() == 6 && !view.resolve(next, 4) && view.network_id(next, {world, scene.entities[1].id}) == 5,
                "respawn keeps the connection's counter");
        view.leave(next);
        scene.changed({first});
        view.publish(scene, c.out);
        require(!c.out.pending() && !scene.reads && !view.resolve(next, 5), "no recipients or reads after leave");
    }
}

CIRCUIT_TEST("entity view waits for the actual chunk batch and emits both protocols' entity payloads") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        Scene scene(bundle);
        for (auto kind : {EntityKind::item, EntityKind::falling_block, EntityKind::primed_tnt, EntityKind::arrow,
                          EntityKind::snowball, EntityKind::minecart, EntityKind::boat, EntityKind::experience_orb}) {
            Entity e;
            e.id.value = first.value + scene.entities.size();
            e.uuid = {saved.high, saved.low + scene.entities.size()};
            e.set_kind(kind);
            e.position = {48.5, 3.25, 48.5};
            if (kind == EntityKind::item) e.item().stack = {items::stone, 3};
            if (kind == EntityKind::falling_block) e.falling().carried = blocks::stone();
            if (kind == EntityKind::primed_tnt) e.tnt().fuse = 42;
            if (kind == EntityKind::boat) e.boat().variant = 2;
            if (kind == EntityKind::experience_orb) e.orb().experience = 13;
            scene.entities.push_back(e);
        }
        EntityView view(bundle, 20);
        Client c(bundle);
        view.join(c.connect(), camera(0.5, 80, 3));
        view.publish(scene, c.out);
        require(c.take(a).size() == 35 && !view.resolve(a, 20) && !scene.reads, "nothing before the far corner is sent");
        view.publish(scene, c.out);
        const auto packets = c.take(a);
        require(packets.at(33) == c.wire.chunk_batch_finished(32), "frozen second batch");
        std::size_t index = 34;
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        for (const auto& e : scene.entities) {
            const auto id = 20 + static_cast<int>(e.id.value - first.value);
            require(view.resolve(a, id) == EntityView::Target{world, e.id}, "logical order");
            const auto& bytes = packets.at(index++);
            if (e.kind == EntityKind::experience_orb && bundle.protocol == 769) {
                protocol::Reader orb(bytes);
                require(orb.varint() == c.packet("add_experience_orb") && orb.varint() == id &&
                        orb.f64() == 48.5 && orb.f64() == 3.25 && orb.f64() == 48.5 && orb.i16() == 13 && !orb.remaining(),
                        "legacy orb has a short value and no UUID");
                continue;
            }
            c.spawn(bytes, id, e, {e.uuid.high, e.uuid.low});
            if (e.kind == EntityKind::item)
                require(packets.at(index++) == c.wire.item_metadata(id, {tables.item_id("minecraft:stone").value(), 3, 0, {}}),
                        "item stack follows spawn");
            if (e.kind == EntityKind::falling_block)
                require(bytes == c.wire.spawn_entity(id, {e.uuid.high, e.uuid.low}, tables.entity_type("minecraft:falling_block").value(),
                                                     e.position, 0, 0, 0, tables.state_id("minecraft:stone").value(), {}),
                        "carried block in spawn data");
            if (e.kind == EntityKind::primed_tnt) require(packets.at(index++) == c.wire.tnt_metadata(id, 42), "initial fuse");
            if (e.kind == EntityKind::experience_orb)
                require(packets.at(index++) == c.wire.orb_metadata(id, 13), "modern orb has a separate value");
        }
        require(index == packets.size(), "no extra packets");
        view.publish(scene, c.out);
        const auto final = c.take(a);
        require(final.size() == 19 && final.back() == c.wire.chunk_batch_finished(17),
                "finish the 81-column view without duplicating entities");
        scene.entities[2].tnt().fuse = 41;
        scene.changed({scene.entities[2].id});
        view.publish(scene, c.out);
        std::vector<Bytes> expected;
        if (c.wire.orbs_are_entities()) expected.push_back(c.wire.orb_metadata(27, 13));
        expected.push_back(c.wire.tnt_metadata(22, 41));
        require(c.take(a) == expected, "the queued orb value precedes the changed fuse");
        scene.changed({});
        view.publish(scene, c.out);
        require(c.take(a).empty(), "no further metadata");
    }
}

CIRCUIT_TEST("modern orbs repeat nonzero values only for the original tracking interval") {
    const auto& bundle = **BundleRegistry::select_for_simulation("java-1.21.8");
    for (bool shared : {false, true}) {
        Scene scene(bundle);
        for (int value : {0, -5}) {
            auto orb = item({first.value + scene.entities.size()}, 1.5);
            orb.set_kind(EntityKind::experience_orb);
            orb.orb().experience = value;
            scene.entities.push_back(orb);
        }
        EntityView view(bundle, 2);
        if (shared) view.allocate_shared();
        Client c(bundle);
        view.join(c.connect(), camera(0.5));
        view.publish(scene, c.out);
        const auto initial = c.take(a);
        require(!initial.empty() && initial.back() == c.wire.orb_metadata(3, -5), "initial negative value");
        view.publish(scene, c.out);
        require(c.take(a).empty(), "a paused world retains the update");
        scene.changed({});
        view.publish(scene, c.out);
        require(c.take(a) == std::vector<Bytes>{c.wire.orb_metadata(3, -5)}, "repeat a negative value and omit zero");
        view.join(c.connect(), camera(0.5));
        view.publish(scene, c.out);
        const auto late = c.take(b);
        require(!late.empty() && late.back() == c.wire.orb_metadata(3, -5), "a new observer sees the original value");
        scene.changed({});
        view.publish(scene, c.out);
        require(c.take(a).empty() && c.take(b).empty(), "late visibility does not restart the update");
    }
}

CIRCUIT_TEST("entity view fails explicitly before network IDs wrap into the reserved range") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        Scene scene(bundle);
        scene.entities = {item(first, 0.5)};
        EntityView view(bundle, INT32_MAX);
        Client c(bundle);
        view.join(c.connect(), camera(0));
        view.publish(scene, c.out);
        require(view.resolve(a, INT32_MAX) == EntityView::Target{world, first}, "last legal number is usable");
        c.take(a);
        scene.entities.push_back(item({first.value + 1}, 3));
        scene.changed({scene.entities.back().id});
        bool refused = false;
        try {
            view.publish(scene, c.out);
        } catch (const std::overflow_error&) {
            refused = true;
        }
        require(refused && !c.out.pending() && !view.network_id(a, {world, scene.entities.back().id}) &&
                view.resolve(a, INT32_MAX) == EntityView::Target{world, first}, "no wrapped alias or partial spawn");
    }
}

CIRCUIT_TEST("view distance sends the measured rows and unloads exactly the expired columns") {
    // Half widths of consecutive rows at nonnegative Z in the two
    // releases' settled maps. These include points beyond the nominal
    // radius, and exclude the (6, 5) boundary at radius 5.
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        Scene scene(bundle);
        Client c(bundle);
        view::ChunkWatchers view(bundle);
        view.join(c.connect(), {world, {}}, 2);
        std::set<ChunkPos> held;
        std::optional<ChunkPos> last;
        auto check = [&](ChunkPos center, std::initializer_list<int> widths) {
            const auto radius = static_cast<std::uint8_t>(widths.size() - 2);
            view.move(a, {world, center}, radius);
            std::set<ChunkPos> wanted;
            int row = 0;
            for (int width : widths) {
                for (int x = -width; x <= width; ++x) {
                    wanted.insert({center.x + x, center.z + row});
                    wanted.insert({center.x + x, center.z - row});
                }
                ++row;
            }
            bool first = true;
            for (;;) {
                view.publish(scene, c.out);
                const auto packets = c.take(a);
                std::size_t i = 0;
                if (first && last != center)
                    require(packets.at(i++) == c.wire.chunk_center(center.x, center.z), "single center before unloads");
                if (first) {
                    while (i < packets.size() && packets[i] != c.wire.chunk_batch_start()) {
                        protocol::Reader in(packets[i++]);
                        in.varint().value();
                        const auto z = in.i32().value(), x = in.i32().value();
                        require(packets[i - 1] == c.wire.forget_chunk(x, z) && !wanted.contains({x, z}) &&
                                held.erase({x, z}) == 1 && !view.watching(a, {world, {x, z}}), "one expired column");
                    }
                }
                first = false;
                if (i == packets.size()) break;
                require(packets[i++] == c.wire.chunk_batch_start(), "one batch per round");
                const auto n = static_cast<int>(packets.size() - i) - 1;
                require(n > 0 && n <= 32 && packets.back() == c.wire.chunk_batch_finished(n), "exact batch count");
                for (int j = 0; j < n; ++j) {
                    protocol::Reader in(packets[i++]);
                    require(in.varint() == (bundle.protocol == 769 ? 0x28 : 0x27), "chunk data");
                    const ChunkPos pos{in.i32().value(), in.i32().value()};
                    require(wanted.contains(pos) && held.insert(pos).second && view.watching(a, {world, pos}),
                            "send each new column once");
                }
            }
            require(held == wanted, "complete visible set");
            last = center;
        };
        check({}, {3, 3, 3, 3});
        for (ChunkPos center : {ChunkPos{}, {1, 0}, {}, {-1, -1}, {}})
            check(center, {5, 5, 5, 5, 5, 4});
        check({}, {6, 6, 6, 6, 6, 5, 4});
        check({}, {11, 11, 11, 11, 11, 11, 11, 10, 9, 9, 7, 6});
        check({}, {33, 33, 33, 33, 33, 33, 33, 33, 33, 33, 32, 32, 32, 32, 31, 31, 30,
                   30, 29, 29, 28, 27, 26, 26, 25, 24, 23, 21, 20, 19, 17, 15, 13, 9});
        check({}, {3, 3, 3, 3});
        constexpr auto edge = world_border / 16;
        check({edge - 4, -edge + 3}, {3, 3, 3, 3});
        check({-edge + 3, edge - 4}, {3, 3, 3, 3});
    }
}

CIRCUIT_TEST("view distance retires a hidden item and reintroduces it only after its actual column") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        Scene scene(bundle);
        scene.entities = {item(first, 80.5)};
        EntityView view(bundle, 50);
        Client c(bundle);
        view.join(c.connect(), camera(0.5, 100, 4));
        view.join(c.connect(), camera(0.5, 100, 4));
        for (int i = 0; i < 4; ++i) view.publish(scene, c.out);
        c.take(a);
        c.take(b);
        const EntityView::Target target{world, first};
        require(view.resolve(a, 50) == target && view.resolve(b, 50) == target, "both clients see the edge item");
        view.move(a, camera(0.5, 100, 2));
        view.publish(scene, c.out);
        const auto gone = c.take(a);
        require(gone.size() == 69 && gone.back() == c.wire.remove_entities({50}) && !view.resolve(a, 50) &&
                view.resolve(b, 50) == target && c.take(b).empty(), "only the shrinking camera loses its mapping");
        view.move(a, camera(0.5, 100, 4));
        view.publish(scene, c.out);
        require(c.take(a).size() == 34 && !view.network_id(a, target), "the first new ring stops before column five");
        view.publish(scene, c.out);
        const auto again = c.take(a);
        require(again.size() == 36 && again[33] == c.wire.chunk_batch_finished(32) &&
                view.resolve(a, 51) == target && !view.resolve(a, 50) && c.take(b).empty(), "a fresh local number");
        c.spawn(again[34], 51, scene.entities.front(), {saved.high, saved.low});
    }
}

namespace {
// Independent packet fields observed in both versions. Only an actual
// birth has a second metadata snapshot and a delayed movement attribute.
struct AnimalPackets {
    EntityKind kind;
    std::int32_t type;
    float health, speed;
    std::array<std::int16_t, 6> dy;
    bool later;

    Entity animal(std::int32_t age, double y = -60) const {
        Entity e(kind);
        e.id = first;
        e.uuid = saved;
        e.position = {2.5, y, 1.5};
        e.animal().timers = {age, 0, kind == EntityKind::chicken ? std::optional{6800} : std::nullopt, true};
        e.animal().no_gravity = true;
        return e;
    }

    Bytes attributes(std::int32_t id) const {
        return protocol::Writer().varint(0x7c).varint(id).varint(1).varint(later ? 22 : 21)
            .f64(speed).varint(0).take();
    }
    Bytes movement(std::int32_t id, std::int16_t delta) const {
        return protocol::Writer().varint(later ? 0x2e : 0x2f).varint(id).i16(0).i16(delta).i16(0).u8(0).take();
    }
    Bytes adult(std::int32_t id) const {
        return protocol::Writer().varint(later ? 0x5c : 0x5d).varint(id).u8(16).u8(8).u8(0).u8(255).take();
    }
    std::vector<Bytes> appearance(const Entity& e, std::int32_t id, bool birth) const {
        const auto spawn = protocol::Writer().varint(1).varint(id).uuid({e.uuid.high, e.uuid.low}).varint(type)
            .f64(e.position.x).f64(e.position.y).f64(e.position.z)
            .i8(0).i8(0).i8(0).varint(0).i16(0).i16(0).i16(0).take();
        protocol::Writer w;
        w.varint(later ? 0x5c : 0x5d).varint(id).u8(5).u8(8).u8(1).u8(9).u8(3).f32(health).u8(15).u8(0).u8(1);
        if (e.animal().timers.age < 0) w.u8(16).u8(8).u8(1);
        const auto metadata = w.u8(255).take();
        const Bytes delimiter{std::byte{0}};
        if (birth) return {delimiter, spawn, metadata, delimiter, movement(id, 0), metadata};
        return {delimiter, spawn, metadata, attributes(id), delimiter};
    }
};

std::array<AnimalPackets, 3> animal_packets(const VersionBundle& bundle) {
    const bool later = bundle.protocol == 772;
    return {{
        {EntityKind::chicken, 25, 4, 0.25F, {-717, -716, -717, -717, -717, -717}, later},
        {EntityKind::cow, 28, 10, 0.2F, {-1434, -1433, -1434, -1434, -1434, -1434}, later},
        {EntityKind::sheep, later ? 106 : 104, 8, 0.23F, {-1331, -1331, -1331, -1332, -1332, -1332}, later},
    }};
}

std::array<AnimalPackets, 4> active_species(const VersionBundle& bundle) {
    const auto kinds = animal_packets(bundle);
    const bool later = bundle.protocol == 772;
    return {{kinds[0], kinds[1], kinds[2], {EntityKind::pig, later ? 95 : 94, 10, 0.25F, {}, later}}};
}

struct AnimalView {
    explicit AnimalView(const VersionBundle& bundle, view::ChunkProjection projection = view::ChunkProjection::current)
        : scene(bundle), view(bundle, 50, std::numeric_limits<std::size_t>::max(), nullptr, projection), c(bundle) {
        view.allocate_shared();
        view.join(c.connect(), camera(2.5, 5));
        view.allocate_shared();
        view.join(c.connect(), camera(2.5, 5), nullptr, net::RegistryLayout::minimal);
        view.publish(scene, c.out);
        require(c.take(a).size() == 4 && c.take(b).size() == 4, "both clients received the empty column");
    }

    void both(const std::vector<Bytes>& expected) {
        const auto left = c.take(a), right = c.take(b);
        require(left == expected && right == expected, "exact ordered packets in both registry layouts");
    }

    Scene scene;
    EntityView view;
    Client c;
};
} // namespace

CIRCUIT_TEST("walking cows deliver velocity, landing, movement and head turns to each current observer") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, portal_rules);
        const bool later = bundle.protocol == 772;
        AnimalView s(bundle);
        const auto cow = animal_packets(bundle)[1];
        s.scene.entities.reserve(2);
        auto& e = s.scene.entities.emplace_back(cow.animal(0));
        auto& mate = s.scene.entities.emplace_back(cow.animal(0));
        e.animal().no_gravity = false;
        e.animal().timers.no_ai = false;
        auto& brain = e.animal().activity;
        brain.origin = animal::CowOrigin::mobile;
        mate.id = {first.value + 1};
        mate.uuid = {saved.high, saved.low + 1};
        mate.position.x += 2;
        const Bytes delimiter{std::byte{0}};
        const auto spawn = [&](std::int8_t yaw, std::int8_t head, std::int16_t vx, std::int16_t vy) {
            return protocol::Writer().varint(1).varint(3).uuid({saved.high, saved.low}).varint(28)
                .f64(e.position.x).f64(-60).f64(1.5).i8(0).i8(yaw).i8(head).varint(0)
                .i16(vx).i16(vy).i16(0).take();
        };
        const auto meta = protocol::Writer().varint(later ? 0x5c : 0x5d).varint(3)
            .u8(9).u8(3).f32(10).u8(255).take();
        const auto speed = [&](std::int16_t vx) {
            return protocol::Writer().varint(later ? 0x5e : 0x5f).varint(3).i16(vx).i16(-627).i16(0).take();
        };
        const auto head = [&](std::int8_t yaw) {
            return protocol::Writer().varint(later ? 0x4c : 0x4d).varint(3).i8(yaw).take();
        };
        s.view.announce(world, e, s.c.out);
        s.both({delimiter, spawn(0, 0, 0, 0), meta, delimiter, cow.movement(3, 0), meta});
        s.view.announce(world, mate, s.c.out, false);
        s.both(cow.appearance(mate, 4, false));
        const auto move = [&](std::vector<Bytes> expected) {
            s.scene.changed({first, mate.id});
            e.last_tick = s.scene.tick;
            brain.elapsed = static_cast<std::uint8_t>(e.last_tick - 1);
            s.view.publish(s.scene, s.c.out);
            s.both(expected);
            // The next turn comes three ticks later (seen/walkers).
            for (int i = 0; i < 2; ++i) s.view.publish(s.scene, s.c.out);
            s.both({});
        };
        s.view.publish(s.scene, s.c.out); // a newborn is told again in the second tick after this one
        brain.target = mate.uuid;
        e.velocity.y = -0.0784000015258789;
        move({speed(0), cow.attributes(3), head(-8)});
        e.on_ground = true;
        const auto landed = protocol::Writer().varint(later ? 0x1f : 0x20).varint(3).f64(2.5).f64(-60).f64(1.5)
            .f64(0).f64(e.velocity.y).f64(0).f32(0).f32(0).boolean(true).take();
        move({landed, head(-15)});
        move({head(-22)});
        e.position.x += later ? 0.04000000119209268 : 0.03920000253915745;
        e.velocity.x = later ? 0.021840003187656484 : 0.02140320387241858;
        brain.yaw = 270;
        brain.waypoint_code = 6;
        const auto first_step = protocol::Writer().varint(later ? 0x2f : 0x30).varint(3)
            .i16(later ? 164 : 161).i16(0).i16(0).i8(-64).i8(0).boolean(true).take();
        move({speed(later ? 174 : 171), first_step, head(-29)});
        e.position.x = 2.5 + (later ? 0.10184000557184181 : 0.09980320895073369);
        e.velocity.x = later ? 0.033764646313195555 : 0.03308935454413623;
        const auto step = protocol::Writer().varint(later ? 0x2e : 0x2f).varint(3)
            .i16(later ? 253 : 248).i16(0).i16(0).boolean(true).take();
        move({speed(later ? 270 : 264), step, head(-36)});
        s.view.move(b, camera(8.5, 5));
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{s.c.wire.remove_entities({3})} &&
                !s.view.resolve(b, 3), "moving away hides the walker alone");
        s.view.move(b, camera(2.5, 5));
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{
                    delimiter, spawn(-64, -36, later ? 270 : 264, -627), meta, cow.attributes(3), delimiter},
                "re-entry gets the current body, head and velocity without stale deltas");
    }
}

CIRCUIT_TEST("walking adults born in the world regain the same visible heading and speed on re-entry") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, portal_rules);
        const auto observe = [&](animal::CowOrigin origin) {
            AnimalView s(bundle);
            auto& e = s.scene.entities.emplace_back(animal_packets(bundle)[1].animal(0));
            e.animal().activity.origin = origin;
            e.animal().no_gravity = false;
            e.animal().timers.no_ai = false;
            e.animal().activity.yaw = 270;
            e.velocity = {0.02, -0.0784, 0};
            s.view.announce(world, e, s.c.out, false);
            auto first_seen = s.c.take(b);
            require(first_seen.size() == 5 && first_seen == s.c.take(a), "restored walker shown to both observers");
            s.view.move(b, camera(8.5, 5));
            s.view.publish(s.scene, s.c.out);
            s.c.take(b);
            for (int i = 0; i < 2; ++i) s.view.publish(s.scene, s.c.out); // until its turn
            e.position.x += 0.1;
            e.animal().activity.yaw = 180;
            s.scene.changed({first});
            e.last_tick = s.scene.tick;
            s.view.publish(s.scene, s.c.out);
            auto delta = s.c.take(a);
            require(!delta.empty() && s.c.take(b).empty(), "one visible turn");
            s.view.move(b, camera(2.5, 5));
            s.view.publish(s.scene, s.c.out);
            auto returned = s.c.take(b);
            require(returned.size() == 5 && returned != first_seen && s.c.take(a).empty(), "fresh heading on re-entry");
            return std::array{first_seen, delta, returned};
        };
        require(observe(animal::CowOrigin::walking_born) == observe(animal::CowOrigin::mobile),
                "the movement wire format is independent of the birthplace");
    }
}

CIRCUIT_TEST("a visible born cow starts walking without being retired or respawned") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, portal_rules);
        const bool later = bundle.protocol == 772;
        AnimalView s(bundle);
        auto& e = s.scene.entities.emplace_back(animal_packets(bundle)[1].animal(0));
        e.animal().activity.origin = animal::CowOrigin::born;
        e.animal().no_gravity = false;
        e.animal().timers.no_ai = false;
        s.view.announce(world, e, s.c.out, false);
        require(s.c.take(a).size() == 5 && s.c.take(b).size() == 5, "original visible number");
        e.animal().activity.origin = animal::CowOrigin::walking_born;
        e.velocity = {0.02, -0.0784, 0};
        e.position.x += .125;
        e.animal().activity.yaw = 270;
        s.scene.changed({first});
        e.last_tick = s.scene.tick;
        s.view.publish(s.scene, s.c.out);
        const auto turn = protocol::Writer().varint(later ? 0x2f : 0x30).varint(3)
            .i16(512).i16(0).i16(0).i8(-64).i8(0).boolean(false).take();
        // The head goes with the body.
        s.both({s.c.wire.entity_motion(3, e.velocity), turn, s.c.wire.head_rotation(3, 270)});
        require(s.view.network_id(a, {world, first}) == 3 && s.view.network_id(b, {world, first}) == 3,
                "both clients still address the original id");
        s.view.publish(s.scene, s.c.out);
        s.both({});
    }
}

CIRCUIT_TEST("walking cow deltas handle turns, accumulated velocity and large steps without probing hidden peers") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, portal_rules);
        const bool later = bundle.protocol == 772;
        AnimalView s(bundle);
        auto& e = s.scene.entities.emplace_back(animal_packets(bundle)[1].animal(0));
        auto& brain = e.animal().activity;
        brain.origin = animal::CowOrigin::mobile;
        e.animal().no_gravity = false;
        e.animal().timers.no_ai = false;
        brain.target = {saved.high, saved.low + 1};
        s.view.announce(world, e, s.c.out, false);
        const Bytes delimiter{std::byte{0}};
        const auto spawn = protocol::Writer().varint(1).varint(3).uuid({saved.high, saved.low}).varint(28)
            .f64(2.5).f64(-60).f64(1.5).i8(0).i8(0).i8(0).varint(0).i16(0).i16(0).i16(0).take();
        const auto meta = protocol::Writer().varint(later ? 0x5c : 0x5d).varint(3)
            .u8(9).u8(3).f32(10).u8(255).take();
        s.both({delimiter, spawn, meta, animal_packets(bundle)[1].attributes(3), delimiter});
        const auto next = [&] {
            s.scene.changed({first});
            e.last_tick = s.scene.tick;
            s.view.publish(s.scene, s.c.out);
            require(s.scene.reads == 1, "read only the published actor once");
            for (int i = 0; i < 2; ++i) s.view.publish(s.scene, s.c.out); // until the next turn (seen/walkers)
        };
        e.velocity.x = 0.0003;
        next();
        s.both({});
        e.velocity.x = 0.0004;
        brain.yaw = 90;
        next();
        s.both({protocol::Writer().varint(later ? 0x5e : 0x5f).varint(3).i16(3).i16(0).i16(0).take(),
                protocol::Writer().varint(later ? 0x31 : 0x32).varint(3).i8(64).i8(0).boolean(false).take()});
        const auto far = camera(8.5, 100);
        s.view.move(a, far);
        s.view.move(b, far);
        e.position.x += 8;
        next();
        s.both({protocol::Writer().varint(later ? 0x1f : 0x20).varint(3).f64(10.5).f64(-60).f64(1.5)
            .f64(e.velocity.x).f64(0).f64(0).f32(90).f32(0).boolean(false).take()});
    }
}

CIRCUIT_TEST("stationary animal births separate initial metadata from active ticks and cooldown") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        for (const auto& p : animal_packets(bundle)) {
            for (int age : {-2, 0, 3}) {
                AnimalView s(bundle);
                auto& e = s.scene.entities.emplace_back(p.animal(age));
                s.view.announce(world, e, s.c.out);
                s.both(p.appearance(e, 3, true));
                s.view.publish(s.scene, s.c.out);
                s.both({});
                for (int step = 1; step <= 4; ++step) {
                    e.animal().timers = animal::tick(e.animal().timers).value().timers;
                    s.scene.changed({first});
                    s.view.publish(s.scene, s.c.out);
                    require(s.scene.reads == 1, "one shared snapshot for two viewers");
                    if (step == 1) s.both({p.attributes(3)});
                    else if (age == -2 && step == 2) s.both({p.adult(3)});
                    else s.both({});
                }
            }
        }
    }
}

CIRCUIT_TEST("stationary animals announce mature position before age and first attributes") {
    // Include two negative half-unit ties, which distinguish floor(x + 0.5)
    // from rounding away from zero or to the nearest even integer.
    constexpr std::array ys{-53., -53.1, -53.5, -53.999875, -53.0001220703125, -53.0003662109375};
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        for (const auto& p : animal_packets(bundle)) {
            for (std::size_t i = 0; i < ys.size(); ++i) {
                AnimalView s(bundle);
                auto& e = s.scene.entities.emplace_back(p.animal(-1, ys[i]));
                s.view.announce(world, e, s.c.out);
                s.both(p.appearance(e, 3, true));
                e.animal().timers.age = 0;
                e.position.y -= animal::dimensions(*animal_species(e.kind), 0)->height / 4;
                s.scene.changed({first});
                s.view.publish(s.scene, s.c.out);
                s.both({p.movement(3, p.dy[i]), p.adult(3), p.attributes(3)});
                s.scene.changed({first});
                s.view.publish(s.scene, s.c.out);
                s.both({});
            }
        }
    }
}

CIRCUIT_TEST("stationary animal snapshots on restore and re-entry contain only the current age") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        for (const auto& p : animal_packets(bundle)) {
            AnimalView s(bundle);
            auto& e = s.scene.entities.emplace_back(p.animal(-1));
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both(p.appearance(e, 3, false));
            s.view.move(b, camera(14.5, 5));
            s.view.publish(s.scene, s.c.out);
            require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{s.c.wire.remove_entities({3})} &&
                    !s.view.resolve(b, 3) && s.view.resolve(a, 3) == EntityView::Target{world, first},
                    "only the departing viewer forgets the animal");
            e.animal().timers.age = 0;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            require(s.c.take(a) == std::vector<Bytes>{p.adult(3)} && s.c.take(b).empty(), "no update outside tracking range");
            s.view.move(b, camera(2.5, 5));
            s.view.publish(s.scene, s.c.out);
            require(s.c.take(a).empty() && s.c.take(b) == p.appearance(e, 3, false) &&
                    s.view.resolve(b, 3) == EntityView::Target{world, first}, "complete current appearance on re-entry");

            AnimalView restored(bundle);
            restored.scene.entities = {e};
            restored.scene.changed({first});
            restored.view.publish(restored.scene, restored.c.out);
            restored.both(p.appearance(e, 3, false));
            restored.scene.changed({first});
            restored.view.publish(restored.scene, restored.c.out);
            restored.both({});
        }
    }
}

CIRCUIT_TEST("stationary animal pending attributes cannot cross retirements or repeat on re-entry") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        const auto kinds = animal_packets(bundle);
        AnimalView s(bundle);
        auto& e = s.scene.entities.emplace_back(kinds[0].animal(-1));
        s.view.announce(world, e, s.c.out);
        s.both(kinds[0].appearance(e, 3, true));
        require(!s.view.retire({world, first}, s.c.out, std::nullopt), "retire all old mappings");
        s.both({s.c.wire.remove_entities({3})});
        e = kinds[1].animal(-1);
        ++e.uuid.low;
        s.view.announce(world, e, s.c.out);
        s.both(kinds[1].appearance(e, 4, true));
        s.view.move(b, camera(14.5, 5));
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{s.c.wire.remove_entities({4})},
                "retire one viewer before the first active tick");
        s.view.move(b, camera(2.5, 5));
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).empty() && s.c.take(b) == kinds[1].appearance(e, 4, false), "current state cancels deferred attributes");
        e.animal().timers.age = 0;
        s.scene.changed({first});
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a) == std::vector<Bytes>{kinds[1].adult(4), kinds[1].attributes(4)} &&
                s.c.take(b) == std::vector<Bytes>{kinds[1].adult(4)}, "each live number receives its own attributes once");
        s.scene.changed({first});
        s.view.publish(s.scene, s.c.out);
        s.both({});
    }
}

CIRCUIT_TEST("stationary animal departures keep unrelated entity removal batches intact") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(v);
        const auto kinds = animal_packets(bundle);
        AnimalView s(bundle);
        auto second = kinds[2].animal(2);
        second.id = {first.value + 1};
        ++second.uuid.low;
        second.position.x += 2;
        s.scene.entities = {kinds[0].animal(-3), second, item({first.value + 2}, 2.5), item({first.value + 3}, 2.5)};
        s.scene.changed({first, second.id, {first.value + 2}, {first.value + 3}});
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).size() == 14 && s.c.take(b).size() == 14, "two animal bundles and two item snapshots");
        s.view.move(b, camera(14.5, 5));
        s.view.publish(s.scene, s.c.out);
        const std::vector<Bytes> gone{s.c.wire.remove_entities({3}), s.c.wire.remove_entities({4}),
                                      s.c.wire.remove_entities({5, 6})};
        require(s.c.take(a).empty() && s.c.take(b) == gone, "separate animal removals and one item batch");
    }
}

CIRCUIT_TEST("a controlled cow delivers its zero speed inside the spawn bundle and again before a tick") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, portal_rules);
        const bool later = bundle.protocol == 772;
        const auto cow = animal_packets(bundle)[1];
        AnimalView s(bundle);
        auto& e = s.scene.entities.emplace_back(cow.animal(0));
        e.animal().timers.no_ai = false;
        e.animal().activity.origin = animal::CowOrigin::controlled;
        const Bytes delimiter{std::byte{0}};
        const auto spawn = protocol::Writer().varint(1).varint(3).uuid({saved.high, saved.low}).varint(28)
            .f64(2.5).f64(-60).f64(1.5).i8(0).i8(0).i8(0).varint(0).i16(0).i16(0).i16(0).take();
        const auto meta = protocol::Writer().varint(later ? 0x5c : 0x5d).varint(3)
            .u8(5).u8(8).u8(1).u8(9).u8(3).f32(10).u8(255).take();
        const auto speed = protocol::Writer().varint(0x7c).varint(3).varint(1).varint(later ? 22 : 21)
            .f64(0).varint(0).take();
        s.view.announce(world, e, s.c.out);
        s.both({delimiter, spawn, meta, speed, delimiter, cow.movement(3, 0), meta, speed});
        s.view.publish(s.scene, s.c.out);
        s.both({});
        s.scene.changed({first});
        s.view.publish(s.scene, s.c.out);
        s.both({});
        s.view.move(b, camera(14.5, 5));
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{s.c.wire.remove_entities({3})} &&
                !s.view.resolve(b, 3), "only the distant viewer loses the mapping");
        s.view.move(b, camera(2.5, 5));
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{delimiter, spawn, meta, speed, delimiter},
                "a returning viewer receives one speed and no birth effects");
        s.scene.changed({first});
        s.view.publish(s.scene, s.c.out);
        s.both({});
    }
}

CIRCUIT_TEST("a pig leaves its baby state before the initial speed and rejoins without replaying either transition") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto pig = active_species(bundle).back();
        AnimalView s(bundle);
        auto& e = s.scene.entities.emplace_back(pig.animal(-1));
        s.view.announce(world, e, s.c.out);
        s.both(pig.appearance(e, 3, true));
        e.animal().timers.age = 0;
        s.scene.changed({first});
        s.view.publish(s.scene, s.c.out);
        s.both({pig.adult(3)}); // changed data is told at once, the speed in the turn (seen/walkers)
        s.scene.changed({});
        s.view.publish(s.scene, s.c.out);
        s.both({pig.attributes(3)});
        s.view.move(b, camera(14.5, 5));
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{s.c.wire.remove_entities({3})} &&
                !s.view.resolve(b, 3), "the pig is hidden from the departing viewer");
        s.view.move(b, camera(2.5, 5));
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).empty() && s.c.take(b) == pig.appearance(e, 3, false),
                "the returning viewer gets one adult pig and its current attributes");
        s.scene.changed({first});
        s.view.publish(s.scene, s.c.out);
        s.both({});
    }
}

CIRCUIT_TEST("controlled sheep and chickens keep the zero override when a viewer returns") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (const auto& species : active_species(bundle)) {
            if (species.kind == EntityKind::cow) continue;
            AnimalView s(bundle);
            auto& e = s.scene.entities.emplace_back(species.animal(0));
            e.animal().timers.no_ai = false;
            e.animal().activity.origin = animal::BreedOrigin::controlled;
            auto zero = species;
            zero.speed = 0;
            const auto speed_packet = zero.attributes(3);
            const auto meta = protocol::Writer().varint(species.later ? 0x5c : 0x5d).varint(3)
                .u8(5).u8(8).u8(1).u8(9).u8(3).f32(species.health).u8(255).take();
            const auto spawn = species.appearance(e, 3, false).at(1);
            const Bytes delimiter{std::byte{0}};
            s.view.announce(world, e, s.c.out);
            s.both({delimiter, spawn, meta, speed_packet, delimiter, species.movement(3, 0), meta, speed_packet});
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both({});
            s.view.move(b, camera(14.5, 5));
            s.view.publish(s.scene, s.c.out);
            require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{s.c.wire.remove_entities({3})} &&
                    !s.view.resolve(b, 3), "one viewer leaves");
            s.view.move(b, camera(2.5, 5));
            s.view.publish(s.scene, s.c.out);
            require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{delimiter, spawn, meta, speed_packet, delimiter},
                    "no stationary AI flag or default movement speed");
        }
    }
}

CIRCUIT_TEST("a calf and a following experience orb retain separate identities and default attributes") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(v, portal_rules);
        const bool later = bundle.protocol == 772;
        const auto cow = animal_packets(bundle)[1];
        AnimalView s(bundle);
        auto calf = cow.animal(-24000);
        calf.animal().no_gravity = false;
        calf.animal().timers.no_ai = false;
        calf.animal().activity.origin = animal::CowOrigin::born;
        Entity xp(EntityKind::experience_orb);
        xp.id = EntityId{first.value + 1};
        xp.uuid = {saved.high, saved.low + 1};
        xp.position = calf.position;
        xp.orb().experience = 3;
        s.scene.entities = {calf, xp};
        s.view.announce(world, calf, s.c.out);
        s.view.announce(world, xp, s.c.out);
        const Bytes delimiter{std::byte{0}};
        const auto spawn = protocol::Writer().varint(1).varint(3).uuid({saved.high, saved.low}).varint(28)
            .f64(2.5).f64(-60).f64(1.5).i8(0).i8(0).i8(0).varint(0).i16(0).i16(0).i16(0).take();
        const auto meta = protocol::Writer().varint(later ? 0x5c : 0x5d).varint(3)
            .u8(9).u8(3).f32(10).u8(16).u8(8).u8(1).u8(255).take();
        const auto type = protocol::ContentTables::for_protocol(bundle.protocol)->entity_type("minecraft:experience_orb");
        std::vector<Bytes> packets{delimiter, spawn, meta, delimiter, cow.movement(3, 0), meta, delimiter,
            s.c.wire.experience_orb(4, {xp.uuid.high, xp.uuid.low}, type.value(), xp.position, 3)};
        packets.push_back(later ? s.c.wire.orb_metadata(4, 3) : s.c.wire.entity_motion(4, {}));
        packets.push_back(delimiter);
        s.both(packets);
        require(s.view.resolve(a, 3) == EntityView::Target{world, first} &&
                s.view.resolve(b, 4) == EntityView::Target{world, xp.id}, "no inherited parent number");
        s.scene.changed({first, xp.id});
        s.view.publish(s.scene, s.c.out);
        std::vector<Bytes> updates;
        if (later) updates.push_back(s.c.wire.orb_metadata(4, 3));
        s.both(updates);
        s.scene.changed({first, xp.id});
        s.view.publish(s.scene, s.c.out);
        s.both({cow.attributes(3)}); // in its turn (seen/walkers)
    }
}

CIRCUIT_TEST("walking flocks use the visible same-species mate for head turns in both registries") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto index : {0, 2, 3}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto packets = active_species(bundle);
        const auto& type = packets[index];
        const auto head = protocol::Writer().varint(type.later ? 0x4c : 0x4d).varint(3).i8(-8).take();
        const auto speed = protocol::Writer().varint(type.later ? 0x5e : 0x5f).varint(3)
            .i16(0).i16(index == 0 ? -376 : -627).i16(0).take();
        for (auto origin : {animal::BreedOrigin::walking_flock, animal::BreedOrigin::flock_born}) {
            for (bool same : {false, true}) {
                AnimalView s(bundle);
                s.scene.entities.reserve(2);
                auto& e = s.scene.entities.emplace_back(type.animal(0));
                auto& mate = s.scene.entities.emplace_back(packets[same ? index : 1].animal(0));
                e.animal().no_gravity = false;
                e.animal().timers.no_ai = false;
                auto& brain = e.animal().activity;
                brain.origin = origin;
                mate.id = {first.value + 1};
                mate.uuid = {saved.high, saved.low + 1};
                mate.position.x += 2;
                s.view.announce(world, e, s.c.out, false);
                s.view.announce(world, mate, s.c.out, false);
                const auto initial = s.c.take(a);
                require(initial.size() == 10 && initial == s.c.take(b) && initial.at(3) == type.attributes(3),
                        "restored adult gets its own speed in both registries");
                brain.target = mate.uuid;
                e.velocity.y = index == 0 ? -0.04704000091552734 : -0.0784000015258789;
                s.scene.changed({first, mate.id});
                e.last_tick = s.scene.tick;
                s.view.publish(s.scene, s.c.out);
                if (same) s.both({speed, head});
                else s.both({speed});
                s.view.publish(s.scene, s.c.out);
                s.both({});

                s.view.move(b, camera(8.5, 5));
                s.view.publish(s.scene, s.c.out);
                require(s.c.take(a).empty() && !s.c.take(b).empty() && !s.view.resolve(b, 3), "hidden walker");
                e.position.x += 0.1;
                brain.yaw = 270;
                s.scene.changed({first, mate.id});
                e.last_tick = s.scene.tick;
                s.view.publish(s.scene, s.c.out);
                require(!s.c.take(a).empty() && s.c.take(b).empty(), "only the visible observer tracks the stride");
                s.view.move(b, camera(2.5, 5));
                s.view.publish(s.scene, s.c.out);
                const auto returned = s.c.take(b);
                require(returned.size() == 5 && returned[1] != initial[1] && returned[3] == type.attributes(3) &&
                        s.c.take(a).empty(), "re-entry sends the new pose and speed once");
            }
        }
    }
}

CIRCUIT_TEST("newborn momentum precedes speed and landing gives both viewers the current absolute pose") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (const auto& species : active_species(bundle)) {
            AnimalView s(bundle);
            auto& e = s.scene.entities.emplace_back(species.animal(-24000));
            e.animal().no_gravity = false;
            e.animal().timers.no_ai = false;
            e.animal().activity.origin = animal::BreedOrigin::born;
            s.view.announce(world, e, s.c.out);
            const auto first_view = s.c.take(a);
            require(first_view.size() == 6 && first_view == s.c.take(b), "both see the birth without a speed override");
            // A newborn is told of in its second and then in every third tick (seen/walkers).
            s.view.publish(s.scene, s.c.out);
            s.both({});
            const auto update = [&](const std::vector<Bytes>& expected) {
                s.scene.changed({first});
                e.last_tick = s.scene.tick;
                s.view.publish(s.scene, s.c.out);
                s.both(expected);
                for (int i = 0; i < 2; ++i) s.view.publish(s.scene, s.c.out); // until the next turn
                s.both({});
            };
            const auto velocity = [&](std::int16_t y) {
                return protocol::Writer().varint(species.later ? 0x5e : 0x5f).varint(3).i16(0).i16(y).i16(0).take();
            };
            const bool chicken = species.kind == EntityKind::chicken;
            e.velocity.y = chicken ? -0.04704000091552734 : -0.0784000015258789;
            update({velocity(chicken ? -376 : -627), species.attributes(3)});
            e.on_ground = true;
            e.velocity.y = -0.0784000015258789;
            const auto landed = protocol::Writer().varint(species.later ? 0x1f : 0x20).varint(3)
                .f64(2.5).f64(-60).f64(1.5).f64(0).f64(e.velocity.y).f64(0).f32(0).f32(0).boolean(true).take();
            if (chicken) update({velocity(-627), landed});
            else update({landed});
            update({});
            s.view.move(b, camera(8.5, 5));
            s.view.publish(s.scene, s.c.out);
            require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{s.c.wire.remove_entities({3})},
                    "leaving clears only the departing viewer's motion history");
            s.view.move(b, camera(2.5, 5));
            s.view.publish(s.scene, s.c.out);
            const auto again = s.c.take(b);
            require(s.c.take(a).empty() && again.size() == 5 && again.at(3) == species.attributes(3),
                    "the new subscription carries the current speed once");
            update({});
        }
    }
}

CIRCUIT_TEST("first generation cameras and prior rules preserve vertical moves without tracking newborn velocity") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool historical : {false, true}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, historical ? portal_rules : player_rules);
            AnimalView s(bundle, historical ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
            const auto species = animal_packets(bundle)[1];
            auto& e = s.scene.entities.emplace_back(species.animal(-24000));
            e.animal().no_gravity = false;
            e.animal().timers.no_ai = false;
            e.animal().activity.origin = animal::BreedOrigin::born;
            s.view.announce(world, e, s.c.out, false);
            require(s.c.take(a).size() == 5 && s.c.take(b).size() == 5, "the test supplies an existing snapshot");
            e.velocity.y = -0.0784000015258789;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both({});
            e.on_ground = true;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both({protocol::Writer().varint(species.later ? 0x2e : 0x2f).varint(3).i16(0).i16(0).i16(0).boolean(true).take()});
        }
    }
}

CIRCUIT_TEST("animal arrow counts follow world turns, survive re-entry and clear on retirement") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto cow = animal_packets(bundle)[1];
        AnimalView s(bundle);
        const EntityView::Target id{world, first};
        auto& body = s.scene.entities.emplace_back(cow.animal(0));
        s.scene.changed({first});
        s.view.publish(s.scene, s.c.out);
        s.both(cow.appearance(body, 3, false));
        std::size_t staged{};
        TraceRecord arrow{};
        arrow.kind = TraceKind::player_arrow_source;
        arrow.c = 42;
        const auto count = [&](int n) {
            server::Wire::PlayerData data{};
            data.arrows = n;
            return s.c.wire.player_data(3, data);
        };
        const auto shoot = [&](Tick when, int shots) {
            s.scene.tick = when - 1;
            s.scene.changed({first});
            body.animal().injury.damage += shots;
            s.view.publish(s.scene, s.c.out, {}, [&] {
                for (int i = 0; i < shots; ++i)
                    s.view.animal_hit(id, &arrow, when, i != 0, 0, {}, s.c.out, staged);
            });
        };
        const auto advance = [&](Tick when) {
            s.scene.tick = when - 1;
            s.scene.changed({});
            s.view.publish(s.scene, s.c.out);
        };
        // An invisible projectile and its absent owner both use the
        // unspecified source, rather than an arbitrary live number.
        const auto motion = s.c.wire.entity_motion(3, {});
        const auto check = [&](int arrows) {
            server::Wire::PlayerData data{};
            data.health = 10 - body.animal().injury.damage;
            data.arrows = arrows;
            s.both({s.c.wire.damage_event(3, 0), motion, s.c.wire.player_data(3, data), motion});
        };
        shoot(31, 1);
        check(1);
        shoot(50, 1);
        check(2);
        shoot(69, 1);
        check(3);
        s.view.move(b, camera(14.5, 5));
        s.view.publish(s.scene, s.c.out);
        require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{s.c.wire.remove_entities({3})},
                "one witness leaves without retiring the target");
        advance(611);
        s.both({});
        require(s.scene.reads == 0, "no full scan before expiry");
        for (int i = 0; i < 10; ++i) s.view.publish(s.scene, s.c.out);
        s.both({});
        advance(612);
        require(s.c.take(a) == std::vector<Bytes>{count(2)} && s.c.take(b).empty(), "only the visible witness");
        s.view.move(b, camera(2.5, 5));
        s.view.publish(s.scene, s.c.out);
        auto back = cow.appearance(body, 3, false);
        back[2] = protocol::Writer().varint(cow.later ? 0x5c : 0x5d).varint(3)
            .u8(5).u8(8).u8(1).u8(9).u8(3).f32(7).u8(12).u8(1).u8(2).u8(15).u8(0).u8(1).u8(255).take();
        require(s.c.take(a).empty() && s.c.take(b) == back, "re-entry gives only the remaining arrows");
        advance(1171);
        s.both({});
        advance(1172);
        s.both({count(1)});
        advance(1751);
        s.both({});
        advance(1752);
        s.both({count(0)});
        shoot(1800, 3);
        check(3);
        advance(2340);
        s.both({});
        advance(2341);
        s.both({count(2)});
        require(!s.view.retire(id, s.c.out, {}), "no deferred removal");
        s.both({s.c.wire.remove_entities({3})});
        body = cow.animal(0);
        ++body.uuid.low;
        s.scene.changed({first});
        s.view.publish(s.scene, s.c.out);
        s.both(cow.appearance(body, 4, false));
        s.view.publish(s.scene, s.c.out); // its first turn
        advance(2901);
        s.both({});
        require(s.scene.reads == 0, "the previous identity left no pending deadline");
    }
}

CIRCUIT_TEST("animal arrow pulses follow the viewer clock and use the motion at the wound") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto cow = animal_packets(bundle)[1];
        enum class Clock { running, stop, final_step, rejoin };
        for (auto clock : {Clock::running, Clock::stop, Clock::final_step, Clock::rejoin}) {
            AnimalView s(bundle);
            const EntityView::Target id{world, first};
            auto& body = s.scene.entities.emplace_back(cow.animal(0));
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both(cow.appearance(body, 3, false));
            TraceRecord shot{};
            shot.kind = TraceKind::player_arrow_source;
            shot.c = 42;
            std::size_t staged{};
            body.velocity = {0, 0, 0.4};
            body.animal().injury.damage = 1;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out, {}, [&] {
                s.view.animal_hit(id, &shot, s.scene.time(), false, 0, {}, s.c.out, staged);
            }, true);
            const auto v0 = s.c.wire.entity_motion(3, body.velocity);
            server::Wire::PlayerData first_hit{};
            first_hit.health = 9;
            first_hit.arrows = 1;
            s.both({s.c.wire.damage_event(3, 0), v0, s.c.wire.player_data(3, first_hit), v0});

            // The first poison pulse struck on world turn 84 after a hit
            // on 71. Only the earlier release damps the NoAI body's speed.
            s.scene.tick += 12;
            s.scene.changed({first});
            body.animal().injury.damage = 2;
            if (!cow.later) for (int i = 0; i < 13; ++i) body.velocity.z *= 0.98;
            const auto v1 = s.c.wire.entity_motion(3, body.velocity);
            server::Wire::PlayerData next{};
            next.health = 8;
            s.view.publish(s.scene, s.c.out, {}, [&] {
                s.view.animal_hit(id, nullptr, s.scene.time(), false, 27, {}, s.c.out, staged);
            }, clock == Clock::final_step);
            const auto damage = s.c.wire.damage_event(3, 27);
            std::vector<Bytes> expected;
            if (clock != Clock::final_step) {
                s.both({damage});
                s.view.publish(s.scene, s.c.out);
                s.both({});
                if (clock == Clock::rejoin) {
                    // Distance can release and then reuse the same entity
                    // number before the next simulation turn.
                    s.view.move(b, camera(14.5, 5));
                    s.view.publish(s.scene, s.c.out);
                    require(s.c.take(a).empty() && s.c.take(b) == std::vector<Bytes>{s.c.wire.remove_entities({3})},
                            "only the witness leaves");
                    s.view.move(b, camera(2.5, 5));
                    s.view.publish(s.scene, s.c.out);
                    const auto initial = s.c.take(b);
                    const auto live = protocol::Writer().varint(cow.later ? 0x5c : 0x5d).varint(3)
                        .u8(5).u8(8).u8(1).u8(9).u8(3).f32(8).u8(12).u8(1).u8(1).u8(15).u8(0).u8(1).u8(255).take();
                    require(s.c.take(a).empty() && initial.size() == 5 && initial[2] == live,
                            "re-entry includes the updated health without old hits");
                }
                if (clock == Clock::running || clock == Clock::rejoin) {
                    s.scene.changed({});
                    body.velocity = {};
                }
                s.view.publish(s.scene, s.c.out, {}, {}, clock == Clock::stop);
            } else expected.push_back(damage);
            if (!cow.later) expected.push_back(v1);
            expected.push_back(s.c.wire.player_data(3, next));
            expected.push_back(v1);
            // Here this is the body's own turn too, and by now it stands still.
            if (clock == Clock::running) expected.push_back(s.c.wire.entity_motion(3, {}));
            if (clock == Clock::rejoin)
                require(s.c.take(a) == expected && s.c.take(b).empty(), "only the continuous observer receives the change");
            else s.both(expected);
            s.view.publish(s.scene, s.c.out, {}, {}, true);
            // After a return its turn comes one publication later.
            if (clock == Clock::rejoin) s.both({s.c.wire.entity_motion(3, {})});
            else s.both({});
        }
    }
}

CIRCUIT_TEST("animal arrow motion precedes first particles and healing but only if it changed") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto cow = animal_packets(bundle)[1];
        for (bool regeneration : {false, true}) {
            AnimalView s(bundle);
            const EntityView::Target id{world, first};
            auto& body = s.scene.entities.emplace_back(cow.animal(0));
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both(cow.appearance(body, 3, false));
            TraceRecord shot{};
            shot.kind = TraceKind::player_arrow_source;
            shot.c = 42;
            std::size_t staged{};
            body.velocity = {0, 0, 0.4};
            body.animal().injury = {1, 10, 0, false, 1};
            if (regeneration) require(body.set_animal_effects({{9, {{0, 112}}}}), "arrow grants regeneration");
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out, {}, [&] {
                s.view.animal_hit(id, &shot, s.scene.time(), false, 0, {}, s.c.out, staged);
            }, true);
            const auto v0 = s.c.wire.entity_motion(3, body.velocity);
            server::Wire::PlayerData first_hit{};
            first_hit.health = 9;
            first_hit.arrows = 1;
            s.both({s.c.wire.damage_event(3, 0), v0, s.c.wire.player_data(3, first_hit), v0});

            // The next turn comes three ticks after the blow (seen/walkers).
            for (int n = 0; n < 2; ++n) s.view.publish(s.scene, s.c.out, {}, {}, true);
            s.both({});
            if (!cow.later) body.velocity.z *= 0.98;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out, {}, {}, true);
            std::vector<Bytes> expected;
            if (!cow.later) expected.push_back(s.c.wire.entity_motion(3, {0, 0, 3136. / 8000}));
            if (regeneration) {
                server::Wire::PlayerData effects{};
                effects.particles.emplace().push_back({"entity_effect", 0xffcd5cab});
                expected.push_back(s.c.wire.player_data(3, effects));
            }
            s.both(expected);
            s.view.publish(s.scene, s.c.out, {}, {}, true);
            s.both({});
            if (!regeneration) continue;

            s.scene.tick += 11;
            s.scene.changed({first});
            if (!cow.later) for (int n = 0; n < 12; ++n) body.velocity.z *= 0.98;
            body.animal().injury = {};
            body.animal().injury.recovered = true;
            s.view.publish(s.scene, s.c.out);
            s.both({});
            s.scene.changed({});
            s.view.publish(s.scene, s.c.out);
            expected.clear();
            if (!cow.later) expected.push_back(s.c.wire.entity_motion(3, {0, 0, 2460. / 8000}));
            server::Wire::PlayerData heal{};
            heal.health = 10;
            expected.push_back(s.c.wire.player_data(3, heal));
            s.both(expected);
        }
    }
}

CIRCUIT_TEST("animal arrow notifications are inactive under old rules and the historical view") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool historical : {false, true}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, historical ? portal_rules : player_rules);
            AnimalView s(bundle, historical ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
            auto cow = animal_packets(bundle)[1];
            auto& body = s.scene.entities.emplace_back(cow.animal(0));
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both(cow.appearance(body, 3, false));
            std::size_t staged{};
            TraceRecord shot{};
            shot.kind = TraceKind::player_arrow_source;
            shot.c = 42;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out, {}, [&] {
                s.view.animal_hit({world, first}, &shot, s.scene.time(), false, 0, {}, s.c.out, staged);
            });
            s.both({});
            require(!staged, "the older view never allocates an injury notification");
        }
    }
}

CIRCUIT_TEST("animal melee health preserves fractional changes and positive remainders in both registry layouts") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        auto cow = animal_packets(bundle)[1];
        AnimalView s(bundle);
        auto& body = s.scene.entities.emplace_back(cow.animal(0));
        const auto publish = [&] {
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
        };
        // Two frozen weak hits measured separately. They share one integer
        // damage code, so the health field must drive the comparison.
        constexpr float punch = 9.792F, sword = 8.79232F;
        require(body.set_animal_health(punch, .208F), "fractional health at subscription");
        const auto original = body.animal().injury.damage;
        publish();
        cow.health = punch;
        s.both(cow.appearance(body, 3, false));
        const auto metadata = [&](float value) {
            server::Wire::PlayerData data{};
            data.health = value;
            if (!value) data.pose = 7;
            return s.c.wire.player_data(3, data);
        };
        const auto stopped = s.c.wire.entity_motion(3, {});
        require(body.set_animal_health(sword, 1.20768F) && body.animal().injury.damage == original,
                "different values in one injury code");
        publish();
        s.both({stopped, metadata(sword), stopped});
        publish();
        s.both({});
        require(body.set_animal_health(punch, .208F), "fractional recovery");
        publish();
        s.both({metadata(punch)});

        const auto remaining = std::numeric_limits<float>::min();
        require(body.set_animal_health(remaining, 10), "positive residual health");
        publish();
        s.both({stopped, metadata(remaining), stopped});
        require(body.set_animal_health(0, 10), "only zero is lethal");
        publish();
        s.both({stopped, metadata(0), stopped});
    }
}

CIRCUIT_TEST("animal melee flushes the first movement at a clock stop and retires delayed observations") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto cow = animal_packets(bundle)[1];
        for (bool active : {false, true}) for (bool stop : {false, true}) {
            AnimalView s(bundle);
            auto& body = s.scene.entities.emplace_back(cow.animal(0));
            if (active) {
                body.animal().timers.no_ai = false;
                body.animal().activity.origin = animal::CowOrigin::controlled;
            }
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            require(s.c.take(a).size() == 5 && s.c.take(b).size() == 5, "both watch the original body");

            TraceRecord attack{};
            attack.kind = TraceKind::player_attack;
            const Vec3 impulse{0, 0, .4F};
            body.velocity = impulse;
            if (active) {
                body.position.z += impulse.z;
                body.velocity.z *= .91F;
            } else if (!cow.later) body.velocity.z *= .98;
            body.animal().injury.damage = 1;
            body.animal().injury.arrow_damage = 1;
            std::size_t staged{};
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out, {}, [&] {
                s.view.animal_hit({world, first}, &attack, s.scene.time(), false, 34, {}, s.c.out, staged, impulse);
            }, stop);
            auto health = server::Wire::PlayerData{};
            health.health = 9;
            const auto v = s.c.wire.entity_motion(3, impulse);
            std::vector<Bytes> hit{s.c.wire.damage_event(3, 34), v, s.c.wire.player_data(3, health), v};
            std::vector<Bytes> step;
            if (active || !cow.later) step.push_back(protocol::Writer().varint(cow.later ? 0x5e : 0x5f).varint(3)
                .i16(0).i16(0).i16(active ? 2912 : 3136).take());
            if (active) step.push_back(protocol::Writer().varint(cow.later ? 0x2e : 0x2f).varint(3)
                .i16(0).i16(0).i16(1638).boolean(false).take());
            if (stop) hit.insert(hit.end(), step.begin(), step.end());
            s.both(hit);
            s.scene.feed.entities.clear();
            s.view.move(b, camera(512.5, 1));
            s.view.publish(s.scene, s.c.out);
            require(s.c.take(a).empty() && !s.c.take(b).empty(), "a camera change does not advance the tracker");
            s.view.move(b, camera(2.5, 5));
            s.view.publish(s.scene, s.c.out);
            const auto back = s.c.take(b);
            const auto number = s.view.network_id(b, {world, first}).value();
            const auto spawn = s.c.wire.spawn_entity(number, {saved.high, saved.low}, 28, body.position,
                                                     0, 0, 0, 0, body.velocity);
            require(s.c.take(a).empty() && std::ranges::count(back, spawn) == 1,
                    "the returning viewer starts at the current feet and velocity");
            s.scene.changed({});
            s.view.publish(s.scene, s.c.out);
            require(s.c.take(a) == (stop ? std::vector<Bytes>{} : step) && s.c.take(b).empty(),
                    "no older displacement reaches the returning observer");
            s.scene.changed({});
            s.view.publish(s.scene, s.c.out);
            s.both({});
            if (!active) continue;
            s.view.publish(s.scene, s.c.out); // until the next turn (seen/walkers)

            // A change of ground state requires the full position and
            // velocity, even if the final relative delta would fit.
            body.velocity = {};
            body.on_ground = true;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out, {}, {}, true);
            const auto landed = protocol::Writer().varint(cow.later ? 0x1f : 0x20).varint(3)
                .f64(2.5).f64(-60).f64(1.5 + double(.4F)).f64(0).f64(0).f64(0)
                .f32(0).f32(0).boolean(true).take();
            s.both({s.c.wire.entity_motion(3, {}), landed});
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out, {}, {}, true);
            s.both({});
        }
    }
}

CIRCUIT_TEST("animal effect profile exposes the stored body and head angles before the first AI turn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool stopped : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        AnimalView s(bundle);
        const auto cow = animal_packets(bundle)[1];
        auto& e = s.scene.entities.emplace_back(cow.animal(0));
        e.animal().timers.no_ai = e.animal().no_gravity = stopped;
        if (!stopped) {
            e.animal().activity.origin = animal::BreedOrigin::mobile;
            e.animal().activity.yaw = 267.75f;
        }
        auto traits = AnimalTraits{.mobile = !stopped, .yaw = stopped ? 91.5f : -92.25f,
                                   .pitch = stopped ? -12.25f : 24.5f};
        require(e.set_animal_traits(traits), "the loaded pitch is part of the first snapshot");
        s.view.announce(world, e, s.c.out, false);
        const auto spawn = protocol::Writer().varint(1).varint(3).uuid({saved.high, saved.low}).varint(28)
            .f64(2.5).f64(-60).f64(1.5).i8(stopped ? -9 : 17).i8(stopped ? 65 : -66).i8(stopped ? 65 : -66)
            .varint(0).i16(0).i16(0).i16(0).take();
        const auto frames = s.c.take(a);
        require(frames == s.c.take(b) && std::ranges::count(frames, spawn) == 1,
                "both layouts see the signed pitch, yaw and head yaw bytes once");
        s.scene.changed({first});
        e.last_tick = s.scene.tick;
        if (!stopped) {
            traits.pitch = 0;
            require(e.set_animal_traits(traits), "first AI turn");
        }
        s.view.publish(s.scene, s.c.out);
        if (stopped) s.both({});
        else s.both({protocol::Writer().varint(s.c.packet("move_entity_rot")).varint(3).i8(-66).i8(0).u8(0).take()});
        s.view.publish(s.scene, s.c.out);
        s.both({});
    }
}

CIRCUIT_TEST("changed display items and worn gear share the viewer's item data allowance") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        AnimalView s(bundle);
        constexpr int size = 64 << 10;
        const auto type = protocol::ComponentCodec::for_protocol(bundle.protocol)->type_id("custom_data").value();
        auto data = protocol::Writer().u8(10).u8(7).u16(1).u8('x').i32(size - 10).raw(Bytes(size - 10)).u8(0).take();
        const ItemStack large{items::stone, 1, 0, ComponentPatch::make(bundle.protocol, {{type, std::move(data)}}, {}, {})};
        for (unsigned i = 0; i < 66; ++i) {
            auto& e = s.scene.entities.emplace_back(i % 2 ? EntityKind::item_display : EntityKind::armor_stand);
            e.id = {first.value + i};
            e.uuid = {saved.high, saved.low + i};
            e.position = {2.5, 0, 1.5};
            e.tick_count = 1;
            s.view.announce(world, e, s.c.out, false);
        }
        require(!s.c.take(a).empty() && !s.c.take(b).empty(), "both viewers track the empty entities");
        s.scene.changed({});
        for (auto& e : s.scene.entities) {
            if (e.kind == EntityKind::item_display) e.exhibit().object.item = large;
            else e.mob().edit_equipped().profile.gear[0] = large;
            s.scene.feed.entities.emplace_back(world, e.id);
        }
        const auto check = [&](int gear, int displays) {
            s.view.publish(s.scene, s.c.out);
            for (auto id : {a, b}) {
                int worn{}, shown{};
                for (const auto& p : s.c.take(id)) if (p.size() > size) {
                    const auto kind = protocol::open_packet(p)->id;
                    worn += kind == s.c.packet("set_equipment");
                    shown += kind == s.c.packet("set_entity_data");
                }
                require(worn == gear && shown == displays, "4 MiB at once, then 64 KiB each turn in entity order");
            }
            s.scene.changed({});
        };
        check(32, 32);
        check(1, 0);
        check(0, 1);
        check(0, 0);
    }
}

CIRCUIT_TEST("item display replacements reach existing viewers including the empty stack") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        AnimalView s(bundle);
        auto& e = s.scene.entities.emplace_back(EntityKind::item_display);
        e.id = first;
        e.uuid = saved;
        e.position = {2.5, 0, 1.5};
        auto& object = e.exhibit().object;
        object.flags = Exhibit::glowing;
        s.view.announce(world, e, s.c.out, false);
        require(!s.c.take(a).empty() && !s.c.take(b).empty(), "both viewers track the empty display");
        for (const auto& item : {ItemStack{items::diamond, 5}, ItemStack{items::stone, 5}, ItemStack{}}) {
            object.item = item;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            protocol::Writer update;
            update.varint(s.c.packet("set_entity_data")).varint(3).u8(23).varint(7).varint(item.count);
            if (!item.empty()) {
                const auto tables = protocol::ContentTables::for_protocol(bundle.protocol);
                update.varint(tables->item_id(items::info(item.item)->name).value()).varint(0).varint(0);
            }
            s.both({update.u8(255).take()});
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both({});
        }
    }
}

namespace {
Entity map_frame() {
    Entity frame(EntityKind::item_frame);
    frame.id = first;
    frame.uuid = saved;
    auto& wall = frame.wall().object;
    wall.cell = {2, 0, 1};
    wall.face = Direction::south;
    wall.item = {items::filled_map, 1};
    frame.position = wall.center(false);
    return frame;
}
} // namespace

CIRCUIT_TEST("teleporting a display updates existing viewers independently of its contents") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (auto kind : {EntityKind::block_display, EntityKind::item_display}) {
            AnimalView s(bundle);
            auto& e = s.scene.entities.emplace_back(kind);
            e.id = first;
            e.uuid = saved;
            e.position = {2.5, 0, 1.5};
            auto& object = e.exhibit().object;
            object.yaw = 30;
            object.pitch = -15;
            s.view.announce(world, e, s.c.out, false);
            require(!s.c.take(a).empty() && !s.c.take(b).empty(), "both viewers track the display");
            e.position.x += 3;
            e.on_ground = true;
            object.flags |= Exhibit::grounded;
            if (kind == EntityKind::item_display) object.item = {items::stone, 1};
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            const auto position = s.c.wire.entity_position(3, e.position, object.yaw, object.pitch, true);
            for (auto viewer : {a, b}) {
                const auto frames = s.c.take(viewer);
                require(std::ranges::count(frames, position) == 1, "the original display moves exactly once");
                const auto metadata = std::ranges::count_if(frames, [&](const auto& frame) {
                    return protocol::open_packet(frame)->id == s.c.packet("set_entity_data");
                });
                require(metadata == (kind == EntityKind::item_display), "only changed contents need metadata");
            }
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both({});
        }
    }
}

CIRCUIT_TEST("teleporting a hanging entity updates the tracked center without another spawn") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        for (auto kind : {EntityKind::item_frame, EntityKind::painting}) {
            AnimalView s(bundle);
            auto& e = s.scene.entities.emplace_back(kind);
            e.id = first;
            e.uuid = saved;
            auto& wall = e.wall().object;
            wall.cell = {2, 0, 1};
            wall.face = Direction::east;
            e.position = wall.center(kind == EntityKind::painting);
            s.view.announce(world, e, s.c.out, false);
            require(!s.c.take(a).empty() && !s.c.take(b).empty(), "both viewers track the wall object");
            wall.cell.z += 3;
            e.position = wall.center(kind == EntityKind::painting);
            e.on_ground = true;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both({s.c.wire.entity_position(3, e.position, wall.yaw(), wall.pitch(), true)});
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
            s.both({});
        }
    }
}

CIRCUIT_TEST("a tracked map frame follows its attachment site within a column") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        AnimalView s(bundle);
        auto& frame = s.scene.entities.emplace_back(map_frame());
        auto& wall = frame.wall().object;
        s.view.announce(world, frame, s.c.out, false);
        const auto sites = [&] {
            std::vector<BlockPos> result;
            s.view.map_frames([&](auto, auto, BlockPos at, auto, const auto&) { result.push_back(at); });
            return result;
        };
        require(sites() == std::vector<BlockPos>(2, wall.cell), "initial map site for both viewers");
        wall.cell.x += 3;
        frame.position = wall.center(false);
        s.scene.changed({first});
        s.view.publish(s.scene, s.c.out);
        require(sites() == std::vector<BlockPos>(2, wall.cell), "unchanged map follows its new anchor");
    }
}

CIRCUIT_TEST("stationary animal rotation updates the body and head without a movement step") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        AnimalView s(bundle);
        auto& e = s.scene.entities.emplace_back(active_species(bundle).back().animal(0));
        s.view.announce(world, e, s.c.out, false);
        require(!s.c.take(a).empty() && !s.c.take(b).empty(), "both viewers track the pig");
        const auto turn = [&](float yaw, float pitch) {
            auto traits = e.animal_traits();
            traits.yaw = yaw;
            traits.pitch = pitch;
            require(e.set_animal_traits(traits), "apply a rotation without moving");
            s.scene.changed({first});
            for (int i = 0; i < 3; ++i) s.view.publish(s.scene, s.c.out); // from one turn to the next (seen/walkers)
        };
        const auto rotation = [&](float yaw, float pitch) {
            return protocol::Writer().varint(s.c.packet("move_entity_rot")).varint(3)
                .angle(yaw).angle(pitch).boolean(e.on_ground).take();
        };
        turn(10, 20);
        s.both({rotation(10, 20), s.c.wire.head_rotation(3, 10)});
        turn(10.1f, 20.1f);
        s.both({});
        turn(10, 25);
        s.both({rotation(10, 25)});
        turn(0, 0);
        s.both({rotation(0, 0), s.c.wire.head_rotation(3, 0)});
    }
}

CIRCUIT_TEST("retiring a filled map frame releases its site before the target is reused") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        AnimalView s(bundle);
        const auto frame = map_frame();
        s.view.announce(world, frame, s.c.out, false);
        int visits{};
        const auto count = [&](auto, auto, auto, auto, const auto&) { ++visits; };
        s.view.map_frames(count);
        require(visits == 2, "both viewers see a map at this site");
        require(!s.view.retire({world, first}, s.c.out, {}), "whole frame removed");
        auto drop = item(first, 2.5);
        drop.item().stack = frame.wall().object.item;
        s.view.announce(world, drop, s.c.out, false);
        s.view.map_frames(count);
        require(visits == 2, "a later loose map cannot inherit the retired frame's site");
    }
}

CIRCUIT_TEST("armadillo metadata ignores scute time but publishes a changed state") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        AnimalView s(bundle);
        auto& e = s.scene.entities.emplace_back(EntityKind::armadillo);
        e.id = first;
        e.uuid = saved;
        e.position = {2.5, 0, 1.5};
        auto& animal = wildlife::as<wildlife::Armadillo>(e.mob().edit_equipped().profile);
        s.view.announce(world, e, s.c.out, false);
        require(!s.c.take(a).empty() && !s.c.take(b).empty(), "both viewers track an adult");
        const auto tick = [&] {
            --animal.scute_time;
            s.scene.changed({first});
            s.view.publish(s.scene, s.c.out);
        };
        tick();
        s.both({});
        animal.state = 1;
        tick();
        s.both({protocol::Writer().varint(s.c.packet("set_entity_data")).varint(3)
            .u8(17).varint(bundle.protocol == 769 ? 28 : 32).varint(1).u8(255).take()});
        tick();
        s.both({});
    }
}

// The turns of bodies as official servers tell them (tools/probe/topics/seen/walkers).
struct Pen {
    explicit Pen(const char* version) : bundle(**BundleRegistry::select_for_replay(version, portal_rules)), scene(bundle), view(bundle, 2), c(bundle) {
        view.allocate_shared();
    }
    const VersionBundle& bundle;
    Scene scene;
    EntityView view;
    Client c;
    int age{-1};

    Entity& add(EntityKind kind, double x) {
        Entity e{kind};
        e.id = {first.value + scene.entities.size()};
        e.uuid = {saved.high, saved.low + scene.entities.size()};
        e.position = {x, 4, .5};
        e.on_ground = true;
        scene.entities.push_back(e);
        return scene.entities.back();
    }
    // One tick in which these bodies changed, and the packets it brought.
    std::vector<std::string> tick(bool all = true, bool frozen = false) {
        if (!frozen) {
            scene.changed({});
            if (all)
                for (const auto& e : scene.entities) scene.feed.entities.emplace_back(world, e.id);
        }
        view.publish(scene, c.out);
        ++age;
        std::vector<std::string> names;
        for (const auto& packet : c.take(a))
            for (const auto* name : {"move_entity_pos", "move_entity_pos_rot", "move_entity_rot", "entity_position_sync",
                                     "rotate_head", "set_entity_motion", "set_entity_data"})
                if (protocol::open_packet(packet)->id == c.packet(name)) names.emplace_back(name);
        return names;
    }
    void watch() {
        view.join(c.connect(), camera(.5));
        (void)tick();
    }
};

CIRCUIT_TEST("a second publication in one turn counts for nobody's cadence") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        std::array<std::vector<std::vector<std::string>>, 2> told;
        for (const bool twice : {false, true}) {
            Pen pen(v);
            for (const auto kind : {EntityKind::cow, EntityKind::zombie, EntityKind::boat, EntityKind::item, EntityKind::item_display})
                pen.add(kind, .5);
            pen.scene.entities[3].item().stack = {items::stone, 1};
            pen.add(EntityKind::arrow, .5).arrow().shot.emplace();
            pen.watch();
            for (int i = 0; i < 130; ++i) {
                for (auto& e : pen.scene.entities) e.position.x += i < 50 ? .009 : 0;
                told[twice].push_back(pen.tick());
                if (!twice) continue;
                pen.view.continue_turn();
                require(pen.tick(false, true).empty(), "nothing happened since");
            }
        }
        require(told[0] == told[1], "the same turns");
    }
}

// Both releases keep a way of up to 0.002762 blocks for themselves and tell 0.002764 (seen/tiny).
CIRCUIT_TEST("very short ways are told when they add up") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) for (const auto kind : {EntityKind::cow, EntityKind::zombie, EntityKind::boat, EntityKind::minecart}) {
        Pen pen(v);
        auto& e = pen.add(kind, .5);
        pen.watch();
        // The way that is told after three more ticks, in 1/4096 blocks.
        const auto way = [&](double x) {
            e.position.x = .5 + x;
            int told{};
            for (int i = 0; i < 3; ++i) {
                pen.scene.changed({});
                pen.scene.feed.entities.emplace_back(world, e.id);
                pen.view.publish(pen.scene, pen.c.out);
                for (const auto& packet : pen.c.take(a)) {
                    auto p = protocol::open_packet(packet).value();
                    if (p.id != pen.c.packet("move_entity_pos")) continue;
                    (void)p.fields.varint();
                    told += p.fields.i16().value();
                }
            }
            return told;
        };
        require(way(.0027) == 0, "0.0027 blocks are kept");
        require(way(.0028) == 11, "0.0028 blocks are told");
        require(way(.004) == 0 && way(.005) == 0, "the next 0.0022 blocks are kept");
        require(way(.006) == 14, "the sum of the steps is told");
    }
}

// Recorded on both releases: seen/cadence "still item" and "carried item".
CIRCUIT_TEST("an item at rest tells at once that it met the ground, a carried one waits for its turn") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) for (const bool carried : {false, true}) {
        Pen pen(v);
        auto& e = pen.add(EntityKind::item, .5);
        e.item().stack = {items::stone, 1};
        pen.watch();
        for (int i = 0; i < 2; ++i) pen.tick();
        int moves{};
        for (int i = 0; i < 40; ++i) {
            // It falls for three ticks and meets the ground in the fourth. A command stops its fall.
            e.velocity.y = i % 4 == 3 ? 0 : carried ? -.04 : -.04 * (i % 4 + 1);
            if (carried) e.position.x += .01;
            moves += static_cast<int>(pen.tick().size());
        }
        require(carried ? moves <= 6 : moves >= 2, "packets of an item that is carried or at rest");
    }
}

CIRCUIT_TEST("creatures are told of their ways in every third tick, allays in every second") {
    for (auto v : {"java-1.21.4", "java-1.21.8"})
        for (const auto& [kind, interval] : {std::pair{EntityKind::zombie, 3}, {EntityKind::cow, 3}, {EntityKind::spider, 3},
                                             {EntityKind::boat, 3}, {EntityKind::minecart, 3}, {EntityKind::allay, 2}}) {
            Pen pen(v);
            pen.add(kind, .5);
            pen.watch();
            for (int age = 1; age < 60; ++age) {
                auto& e = pen.scene.entities.front();
                e.position.x += .01;
                const auto told = pen.tick();
                const bool turn = age % interval == 1;
                require(told == (turn ? std::vector<std::string>{"move_entity_pos"} : std::vector<std::string>{}), "the turns of the kind");
            }
        }
}

CIRCUIT_TEST("a body at rest moves by nothing every sixty ticks, in a frozen world too") {
    for (auto v : {"java-1.21.4", "java-1.21.8"})
        for (auto kind : {EntityKind::zombie, EntityKind::cow, EntityKind::boat, EntityKind::minecart, EntityKind::armor_stand})
            for (bool frozen : {false, true}) {
                Pen pen(v);
                pen.add(kind, .5);
                pen.watch();
                std::vector<int> moves, full;
                for (int age = 1; age <= 1261; ++age)
                    for (const auto& name : pen.tick(false, frozen)) (name == "move_entity_pos" ? moves : full).push_back(age);
                require(moves.size() == 20 && moves.front() == 61 && moves[1] == 121 && moves.back() == 1261, "one in sixty");
                require(full == std::vector{1201}, "the whole position after 400 turns");
            }
}

CIRCUIT_TEST("a jump and a wound do not wait for the turn, a landing and the head do") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        Pen pen(v);
        pen.add(EntityKind::zombie, .5);
        pen.watch();
        using Names = std::vector<std::string>;
        auto& e = pen.scene.entities.front();
        require(pen.tick().empty(), "nothing in the first turn");
        e.position.y += .42;
        e.velocity.y = .33;
        e.on_ground = false;
        require(pen.tick() == Names{"set_entity_motion", "entity_position_sync"}, "the jump, at once");
        e.undead().head_yaw = 90;
        e.position.y += .33;
        require(pen.tick().empty(), "in the air");
        require(pen.tick() == Names{"move_entity_pos", "rotate_head"}, "the next turn");
        e.position.y = 4;
        e.velocity = {};
        e.on_ground = true;
        require(pen.tick().empty(), "the landing waits");
        e.undead().health -= 1;
        require(pen.tick() == Names{"set_entity_motion", "entity_position_sync", "set_entity_data", "set_entity_motion"},
                "a wound tells the place too");
    }
}

CIRCUIT_TEST("who sits on a body is not told to move") {
    for (auto v : {"java-1.21.4", "java-1.21.8"}) {
        Pen pen(v);
        const auto pig = pen.add(EntityKind::zombie, .5).id;
        pen.add(EntityKind::boat, .5).boat().ride.edit().seats[0].creature = pig;
        pen.watch();
        for (int age = 1; age < 130; ++age) {
            for (auto& e : pen.scene.entities) e.position.x += .01;
            require(pen.tick().size() == (age % 3 == 1), "the boat alone");
        }
        pen.scene.entities.back().boat().ride.edit().seats[0] = {};
        pen.scene.entities.front().position.z += 1;
        require(pen.tick() == std::vector<std::string>{"move_entity_pos", "move_entity_pos"}, "the place of the rider too after the ride");
    }
}
