// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include <algorithm>

namespace circuit::test::avatar {
namespace {
WorldDump meadow(const char* version, bool grief) {
    Host start(version, portal_rules);
    start.tick({ticket(7, {}, 0), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"mobGriefing", grief ? 1 : 0}});
    auto state = start.engine->dump();
    auto& sheep = state.level(level).entities.emplace_back(EntityKind::sheep);
    sheep.assign_spawn_id({1});
    sheep.uuid = {3, 46};
    sheep.position = {3.5, 1, 3.5};
    sheep.own_random = 0; // the first eligible trial starts grazing
    sheep.animal().activity.origin = animal::BreedOrigin::controlled;
    sheep.animal().no_gravity = true;
    sheep.animal().sheared = true;
    state.next_entity_id = 2;
    return state;
}

struct Grazing : Host {
    net::ConnId peer{};
    std::size_t offset{};
    int target{};
    std::vector<int> channels{packet("entity_event"), packet("set_entity_data")};

    std::vector<Bytes> sheep_adds(std::vector<Bytes> packets) const {
        std::erase_if(packets, [&](const Bytes& body) {
            auto p = protocol::open_packet(body).value();
            if (p.id != packet("add_entity")) return false;
            (void)p.fields.varint().value();
            return p.fields.uuid().value() != protocol::Uuid{3, 46};
        });
        return packets;
    }

    Grazing(const char* version, const WorldDump& world, runtime::EngineFactory factory, view::ChunkProjection camera)
        : Host(version, portal_rules, &world, 0, true, {}, false, 2, false, factory,
               std::numeric_limits<std::size_t>::max(), camera) {
        join();
        const auto other = network.connect(bundle.protocol);
        peer = other->id();
        network.admit({other, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        network.receive(peer, play("accept_teleportation").varint(1).take());
        tick();
        tick();
        const auto adds = sheep_adds(selected({packet("add_entity")}));
        require(adds.size() == 1 && adds == sheep_adds(selected(peer, offset, {packet("add_entity")})), "one shared sheep");
        target = protocol::open_packet(adds.front())->fields.varint().value();
    }
    void start() {
        const auto grass = registry::find_block(bundle.schema.content_release, "grass_block").value();
        tick({place({3, 0, 3}, BlockState::registered(registry::block(grass).default_state))});
        if (!began()) tick();
        require(began(), "a new grazing decision at the grass block");
    }
    bool began() const {
        return std::ranges::count(engine->events(), TraceKind::sheep_grazing, &TraceRecord::kind) == 1;
    }
    std::vector<Bytes> feedback(bool second) {
        auto frames = second ? selected(peer, offset, channels) : selected(channels);
        std::erase_if(frames, [&](const auto& bytes) {
            auto p = protocol::open_packet(bytes).value();
            return p.id == packet("entity_event") ? p.fields.i32().value() != target : p.fields.varint().value() != target;
        });
        return frames;
    }
};

CIRCUIT_TEST("a grazing sheep sends one eating status to both viewers and restores its coat 35 ticks later") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool grief : {false, true}) {
        const auto state = meadow(version, grief);
        Grazing h(version, state, grief ? runtime::strict_engine_factory() : oracle::oracle_engine_factory(),
                  view::ChunkProjection::current);
        h.start();
        const auto eat = protocol::Writer().varint(h.bundle.protocol == 769 ? 31 : 30).i32(h.target).u8(10).take();
        const auto coat = protocol::Writer().varint(h.bundle.protocol == 769 ? 93 : 92).varint(h.target)
                              .u8(17).u8(0).u8(0).u8(255).take();
        for (int delta = 0; delta <= 39; ++delta) {
            if (delta) h.tick();
            std::vector<Bytes> expected;
            if (!delta) expected.push_back(eat);
            if (delta == 35) expected.push_back(coat);
            require(h.feedback(false) == expected && h.feedback(true) == expected, "exact start and change packets");
            require(h.began() == (delta == 0), "no repeat status during a bite");
        }
    }
}

CIRCUIT_TEST("a grazing start is local to an active subscription and absent from the historical view") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool legacy : {false, true}) {
        const auto state = meadow(version, false);
        Grazing h(version, state, runtime::server_engine_factory(), legacy ? view::ChunkProjection::first_generation
                                                                         : view::ChunkProjection::current);
        if (!legacy) {
            h.command("tp Bob 200.5 0 0.5");
            h.tick();
            h.network.receive(h.peer, h.play("accept_teleportation").varint(2).take());
            h.tick();
            require(!h.selected(h.peer, h.offset, {h.packet("remove_entities")}).empty(), "the sheep left view");
        }
        h.start();
        std::vector<Bytes> expected;
        if (!legacy) expected.push_back(h.wire.entity_event(h.target, 10));
        require(h.feedback(false) == expected && h.feedback(true).empty(), "receiver-specific status");
        if (legacy) continue;
        h.command("tp Bob 0.5 0 0.5");
        h.tick();
        h.network.receive(h.peer, h.play("accept_teleportation").varint(3).take());
        h.tick();
        const auto seen = h.sheep_adds(h.selected(h.peer, h.offset, {h.packet("add_entity"), h.packet("entity_event")}));
        require(seen.size() == 1 && protocol::open_packet(seen.front())->id == h.packet("add_entity"),
                "ordinary resubscription does not start the animation a second time");
    }
}
CIRCUIT_TEST("a sheep bite precedes continuous metadata but the final paused step flushes it exactly once") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool last : {false, true}) {
        const auto initial = meadow(version, last);
        Grazing h(version, initial, runtime::strict_engine_factory(), view::ChunkProjection::current);
        h.start();
        const auto check = [&](const std::vector<Bytes>& expected) {
            require(h.feedback(false) == expected && h.feedback(true) == expected, "both viewers observe one change");
        };
        check({h.wire.entity_event(h.target, 10)});
        for (int i = 1; i < 34; ++i) h.tick();
        check({});
        const auto before = h.engine->entity(level, {1}).value();
        require(before.animal().sheared && before.animal().timers.grazing == 6, "no early regrowth");
        const auto steps = [&](unsigned left) {
            h.sessions.ticking({20, true, left}, view::Sessions::TickNotice::none, h.out);
        };
        const auto republish = [&] {
            h.sessions.publish(*h.engine, h.out);
            h.out.flush();
            check({});
        };
        const auto clear = protocol::Writer().varint(h.bundle.protocol == 769 ? 93 : 92).varint(h.target)
                               .u8(17).u8(0).u8(0).u8(255).take();
        steps(last ? 1 : 2);
        h.tick();
        const auto after = h.engine->entity(level, {1}).value();
        require(!after.animal().sheared && after.animal().timers.grazing == 5, "the bite has committed");
        if (last) check({clear});
        else check({});
        steps(last ? 0 : 1);
        republish();
        republish();
        if (last) steps(1);
        h.tick();
        if (last) check({});
        else check({clear});
        steps(0);
        republish();
    }
}

CIRCUIT_TEST("a returning observer receives the current coat instead of a queued field update") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto initial = meadow(version, false);
        Grazing h(version, initial, runtime::strict_engine_factory(), view::ChunkProjection::current);
        h.start();
        for (int i = 0; i < 34; ++i) h.tick();
        const auto old = h.peer;
        h.network.leave(old);
        const auto next = h.network.connect(h.bundle.protocol);
        h.peer = next->id();
        require(h.peer.slot == old.slot && h.peer.generation != old.generation, "slot reuse");
        h.network.admit({next, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(h.peer, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.tick();
        h.offset = 0;
        const auto bodies = h.feedback(true);
        require(bodies.size() == 1, "one initial metadata packet for the returning viewer");
        auto data = protocol::open_packet(bodies.front()).value();
        require(data.id == h.packet("set_entity_data") && data.fields.varint() == h.target &&
                data.fields.u8() == 5 && data.fields.varint() == 8 && data.fields.boolean() == true &&
                data.fields.u8() == 9 && data.fields.varint() == 3 && data.fields.f32() == 8 &&
                data.fields.u8() == 255 && !data.fields.remaining(), "unshorn white wool is implicit at spawn");
    }
}

CIRCUIT_TEST("a grass bite sends the original state before the block and the coat to both viewers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool last : {false, true}) {
        const auto initial = meadow(version, true);
        Grazing h(version, initial, last ? runtime::strict_engine_factory() : oracle::oracle_engine_factory(),
                  view::ChunkProjection::current);
        h.start();
        const bool plant = last == (h.bundle.protocol == 769);
        if (plant) {
            const auto grass = registry::find_block(h.bundle.schema.content_release, "short_grass").value();
            h.tick({place({3, 1, 3}, BlockState::registered(registry::block(grass).default_state))});
        } else h.tick();
        for (int i = 2; i < 34; ++i) h.tick();
        (void)h.feedback(false);
        (void)h.feedback(true);
        const std::vector<int> kinds{h.packet("level_event"), h.packet("block_update"), h.packet("section_blocks_update"),
                                     h.packet("set_entity_data"), h.packet("block_changed_ack")};
        const auto check = [&](const std::vector<Bytes>& expected) {
            require(h.selected(kinds) == expected && h.selected(h.peer, h.offset, kinds) == expected,
                    "independent delivery without duplicate changes or interaction receipts");
        };
        const protocol::WirePosition at{3, plant ? 1 : 0, 3};
        const auto event = h.wire.level_event(2001, at, plant ? 2048 : 9);
        const auto change = h.wire.block_update(at, plant ? 0 : 10);
        const auto coat = protocol::Writer().varint(h.packet("set_entity_data")).varint(h.target)
                              .u8(17).u8(0).u8(0).u8(255).take();
        h.sessions.ticking({40, true, last ? 1u : 2u}, view::Sessions::TickNotice::none, h.out);
        h.tick();
        require(h.engine->block(level, {at.x, at.y, at.z})->is_air() == plant, "terrain is already committed");
        if (last) check({event, change, coat});
        else check({event});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        check({});
        h.tick();
        if (last) check({});
        else check({change, coat});
    }
}

CIRCUIT_TEST("a deferred grazing update belongs only to the still current state and original camera") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool overwrite : {false, true}) {
        const auto initial = meadow(version, true);
        Grazing h(version, initial, runtime::strict_engine_factory(), view::ChunkProjection::current);
        h.start();
        for (int i = 1; i < 34; ++i) h.tick();
        (void)h.feedback(false);
        (void)h.feedback(true);
        const std::vector<int> changes{h.packet("block_update"), h.packet("section_blocks_update")};
        h.tick();
        require(h.selected(changes).empty() && h.selected(h.peer, h.offset, changes).empty(),
                "a continuous step does not expose the new block yet");
        if (overwrite) {
            h.tick({place({3, 0, 3}, blocks::stone())});
            const std::vector<Bytes> fresh{h.wire.block_update({3, 0, 3}, 1)};
            require(h.selected(changes) == fresh && h.selected(h.peer, h.offset, changes) == fresh,
                    "the later write supersedes the pending dirt");
        } else {
            h.network.leave(h.peer);
            const auto next = h.network.connect(h.bundle.protocol);
            require(h.peer.slot == next->id().slot && h.peer.generation != next->id().generation, "new connection");
            h.peer = next->id();
            h.offset = 0;
            h.network.admit({next, {protocol::Uuid{2, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
            h.network.receive(h.peer, h.play("accept_teleportation").varint(1).take());
            h.tick();
            require(h.selected(changes) == std::vector<Bytes>{h.wire.block_update({3, 0, 3}, 10)} &&
                    h.selected(h.peer, h.offset, changes).empty(), "the fresh chunk already contains dirt");
        }
        h.tick();
        require(h.selected(changes).empty() && h.selected(h.peer, h.offset, changes).empty(), "the update is retired");
    }
}

} // namespace
} // namespace circuit::test::avatar
