// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/entities.hpp"
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/net_fakes.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <map>

namespace {
using namespace circuit;
using namespace circuit::test;
using protocol::Bytes;
using view::EntityView;

constexpr auto ow = DimensionId::overworld;

// One complete set_entity_data body for an unmodified stone stack.
Bytes metadata(int version, int id, int count, bool floating) {
    protocol::Writer packet;
    packet.varint(version == 769 ? 0x5d : 0x5c).varint(id);
    if (floating) packet.u8(5).varint(8).boolean(true);
    return packet.u8(8).varint(7).varint(count).varint(1).varint(0).varint(0).u8(0xff).take();
}

struct Observers {
    explicit Observers(const VersionBundle& version) : bundle(version), view(version, 128) {}
    const VersionBundle& bundle;
    EntityView view;
    MemoryNetwork network;
    MemoryOutbox out{network};
    std::map<net::ConnId, std::size_t> read;

    static EntityView::Camera camera(double x) { return {ow, {x, -60, 8.5}, 0, 3}; }
    net::ConnId join(double x) {
        const auto peer = network.connect(bundle.protocol);
        net::JoinRequest login;
        login.peer = peer;
        network.admit(std::move(login));
        require(view.join(peer, camera(x)), "join camera");
        return peer->id();
    }
    std::vector<Bytes> take(net::ConnId id) {
        out.flush();
        std::vector<Bytes> result;
        const auto& packets = network.delivered(id).frames;
        auto& next = read[id];
        while (next < packets.size()) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network.threshold());
            decoder.feed(packets[next++]).value();
            result.push_back(decoder.next().value().value());
            require(!decoder.buffered(), "one message per frame");
        }
        return result;
    }
};

CIRCUIT_TEST("dropped items carry the nondefault gravity bit before the stack on both wire paths") {
    for (int version : {769, 772}) {
        server::Wire wire(version);
        const server::WireStack stack{1, 3};
        const auto plain = metadata(version, 257, 3, false);
        require(wire.item_metadata(257, stack) == plain && wire.item_metadata(257, stack, false) == plain,
                "the old encoding stays byte-identical");
        const auto floating = metadata(version, 257, 3, true);
        protocol::Writer writer;
        wire.item_metadata(writer, 257, stack, true);
        require(writer.take() == floating && wire.item_metadata(257, stack, true) == floating,
                "one gravity flag before the complete slot and one terminator");
    }
}

CIRCUIT_TEST("gravity-free items restored by the active engine keep their identity for late and returning observers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump state;
        state.entity_namespace = entity::Uuid{61, 2};
        state.next_entity_id = 1;
        auto engine = restore_engine(bundle, 41, state);
        Admissions admit;
        engine->advance(admit({AddTicket{1, {0, 0}, 0, TicketType::unknown, 33}}));
        engine->advance(admit({SpawnItem{{8.5, -55, 8.5}, {}, {items::stone, 3}, 32767, 12, true}}));
        auto saved = engine->dump();
        auto& entries = saved.level(ow).entities;
        require(entries.size() == 1 && entries[0].item().command_summon, "one command item in the saved column");
        entries[0].item().no_gravity = true;
        engine = restore_engine(bundle, 41, saved);
        const EntityView::Target target{ow, entries[0].id};
        const auto e = engine->entity(ow, target.second).value();
        require(e.item().no_gravity && e.uuid == entries[0].uuid, "the restored item retained its identity and flag");

        Observers p(bundle);
        const auto alice = p.join(8.5);
        p.view.publish(*engine, p.out);
        const auto first = p.take(alice);
        const auto id = p.view.network_id(alice, target).value();
        require(first.size() == 6 && protocol::open_packet(first[4])->id == 1 &&
                first[5] == metadata(bundle.protocol, id, 3, true), "the column precedes the item and its metadata");
        const auto bob = p.join(8.5);
        require(p.view.allocate(bob) == id, "reserve a different number on the late connection");
        p.view.publish(*engine, p.out);
        const auto late = p.take(bob);
        require(p.take(alice).empty() && late.size() == 6 && p.view.network_id(bob, target) == id + 1 &&
                late.back() == metadata(bundle.protocol, id + 1, 3, true), "late observer gets a full current snapshot");

        p.view.move(alice, Observers::camera(13.5));
        p.view.publish(*engine, p.out);
        require(p.take(alice) == std::vector<Bytes>{server::Wire(bundle.protocol).remove_entities({id})} &&
                !p.view.resolve(alice, id) && p.take(bob).empty(), "only Alice lost sight of the item");
        p.view.move(alice, Observers::camera(8.5));
        p.view.publish(*engine, p.out);
        require(p.take(alice) == std::vector<Bytes>{first[4], first[5]} && p.take(bob).empty(),
                "the returning observer receives the same UUID, number, gravity flag and stack");
    }
}

CIRCUIT_TEST("item stack changes keep the gravity flag implicit after the first appearance") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        WorldDump state;
        state.entity_namespace = entity::Uuid{61, 3};
        state.next_entity_id = 1;
        auto engine = restore_engine(bundle, 41, state);
        Admissions admit;
        engine->advance(admit({AddTicket{1, {0, 0}, 0, TicketType::unknown, 33}}));
        Observers p(bundle);
        const auto alice = p.join(8.5), far = p.join(13.5);
        p.view.publish(*engine, p.out);
        p.take(alice);
        p.take(far);
        for (bool floating : {false, true}) {
            Entity e;
            e.id = {floating ? 2U : 1U};
            e.uuid = {18, e.id.value};
            e.position = {8.5, -55, 8.5};
            e.item().stack = {items::stone, 3};
            e.item().command_summon = true;
            e.item().no_gravity = floating;
            e.item().portal.cooldown = floating ? 0 : 100;
            const EntityView::Target target{ow, e.id};
            p.view.announce(ow, e, p.out);
            const auto initial = p.take(alice);
            const auto number = p.view.network_id(alice, target).value();
            require(initial.size() == 2 && initial[1] == metadata(bundle.protocol, number, 3, floating) &&
                    p.take(far).empty(), "gravity follows the payload independently of command origin and portal cooldown");
            p.view.announce(ow, e, p.out);
            require(p.take(alice).empty(), "an unchanged item is silent");
            e.item().stack.count = 2;
            p.view.announce(ow, e, p.out);
            require(p.take(alice) == std::vector<Bytes>{metadata(bundle.protocol, number, 2, false)},
                    "the snapshot update changes only the stack");
            p.view.stack(target, pack_stack({items::stone, 1}), p.out);
            require(p.take(alice) == std::vector<Bytes>{metadata(bundle.protocol, number, 1, false)} &&
                    p.take(far).empty(), "an ordered stack event leaves the flag untouched");
        }
    }
}
} // namespace
