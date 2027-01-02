// SPDX-License-Identifier: AGPL-3.0-only
// The net/view boundary (include/circuit/net/link.hpp) through the in-memory
// network side the game side's tests use (tests/support/net_fakes.hpp): order,
// shared frames, flushes, kicks and inbound arrival order.
#include "../support/check.hpp"
#include "../support/net_fakes.hpp"
#include <circuit/protocol/framing.hpp>
#include <format>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace {
using namespace circuit;
using circuit::test::MemoryNetwork;
using circuit::test::MemoryOutbox;
using circuit::test::require;

// A packet: id, then `size` bytes of `fill`.
net::Bytes packet(std::uint8_t id, std::size_t size, std::uint8_t fill = 7) {
    net::Bytes p{static_cast<std::byte>(id)};
    p.resize(1 + size, static_cast<std::byte>(fill));
    return p;
}
net::Bytes framed(const net::Bytes& p, std::int32_t threshold) { return protocol::encode_frame(p, threshold); }

std::shared_ptr<test::MemoryPeer> joined(MemoryNetwork& network, std::int32_t protocol = 772) {
    auto peer = network.connect(protocol);
    network.admit({peer, {}, {}});
    return peer;
}
} // namespace

CIRCUIT_TEST("an outbox writes one connection's items in the order sent, at flush") {
    MemoryNetwork network(256);
    network.ready_clients = false;
    MemoryOutbox out(network);
    const auto peer = joined(network);
    const auto chunk = out.share(packet(0x27, 900));
    out.send(peer->id(), packet(0x01, 10));
    out.send(peer->id(), chunk);
    out.send(peer->id(), packet(0x02, 20));
    require(network.delivered(peer->id()).frames.empty() && out.pending() == 3, "nothing is written before the flush");
    out.flush();
    const auto& d = network.delivered(peer->id()).frames;
    require(d.size() == 3 && d[0] == framed(packet(0x01, 10), 256) && d[1] == *chunk && d[2] == framed(packet(0x02, 20), 256),
            "in the order sent");
    require(out.pending() == 0, "the flush empties the outbox");
}

CIRCUIT_TEST("a shared frame is the same bytes for every recipient, framed at the server's threshold") {
    MemoryNetwork network(256);
    network.ready_clients = false;
    MemoryOutbox out(network);
    std::vector<net::ConnId> viewers;
    for (int i = 0; i < 5; ++i) viewers.push_back(joined(network)->id());
    for (const std::size_t size : {std::size_t{10}, std::size_t{4000}}) {
        const auto p = packet(0x27, size);
        const auto frame = out.share(p);
        require(*frame == framed(p, 256), std::format("{} bytes: framed as encode_frame frames it", size));
        out.send(viewers, frame);
    }
    out.flush();
    for (const auto v : viewers) {
        const auto& d = network.delivered(v).frames;
        require(d.size() == 2 && d[0] == framed(packet(0x27, 10), 256) && d[1] == framed(packet(0x27, 4000), 256), "each viewer got both");
    }
    // Above the threshold the frame is compressed: shorter than the packet.
    require(framed(packet(0x27, 4000), 256).size() < 4000, "compressed at the threshold");
}

CIRCUIT_TEST("a kick is the last item of its connection") {
    MemoryNetwork network;
    network.ready_clients = false;
    MemoryOutbox out(network);
    const auto a = joined(network), b = joined(network);
    out.send(a->id(), packet(0x01, 4));
    out.kick(a->id(), "Kicked by an operator");
    out.send(a->id(), packet(0x02, 4)); // after the kick: dropped
    out.send(b->id(), packet(0x03, 4)); // another connection: written
    out.flush();
    const auto& da = network.delivered(a->id());
    require(da.frames.size() == 1 && da.kicked == "Kicked by an operator" && a->closed(), "written up to the kick, then closed");
    require(network.delivered(b->id()).frames.size() == 1 && !b->closed(), "the other connection is unaffected");
    out.send(a->id(), packet(0x04, 4));
    out.flush();
    require(network.delivered(a->id()).frames.size() == 1, "nothing reaches a closed connection");
    const auto batch = network.take_batch();
    require(batch.events.size() == 3 && batch.events.back().from == a->id() &&
                std::holds_alternative<net::Leave>(batch.events.back().payload), "the kick publishes one leave after the joins");
}

CIRCUIT_TEST("items of two outboxes for one connection are ordered by their flushes") {
    MemoryNetwork network;
    network.ready_clients = false;
    MemoryOutbox first(network), second(network);
    const auto peer = joined(network);
    first.send(peer->id(), packet(0x01, 4));
    second.send(peer->id(), packet(0x02, 4));
    second.flush();
    first.flush();
    const auto& d = network.delivered(peer->id()).frames;
    require(d.size() == 2 && d[0] == framed(packet(0x02, 4), 256) && d[1] == framed(packet(0x01, 4), 256), "the second outbox flushed first");
}

CIRCUIT_TEST("one cutoff applies to all connections while the game reads a batch") {
    MemoryNetwork network;
    network.ready_clients = false;
    net::Inbox& inbox = network;
    net::PlayHost& host = network;
    require(inbox.take_batch().cutoff == 0, "initial cutoff");
    const auto a = joined(network), b = joined(network, 769);
    const auto joins = inbox.take_batch();
    require(joins.cutoff == 2 && joins.events.size() == 2, "two joins");
    const auto& first = std::get<net::JoinRequest>(joins.events[0].payload);
    require(first.peer == a && first.peer->protocol() == 772 && joins.events[0].arrival == 1, "read A");
    require(first.main_hand == 1 && first.skin_parts == 0 && first.view_distance == 8, "initial client defaults");

    // A#1 and B#2 arrive after the game reads A, before it reads B.
    host.receive(a->id(), packet(0x10, 2));
    host.receive(b->id(), packet(0x11, 2));
    const auto& second = std::get<net::JoinRequest>(joins.events[1].payload);
    require(second.peer == b && second.peer->protocol() == 769 && joins.events[1].arrival == 2, "read B");
    require(joins.events.size() == 2 && joins.cutoff == 2, "neither new packet enters this batch");

    host.receive(a->id(), packet(0x12, 2));
    const auto next = inbox.take_batch();
    const auto& in = next.events;
    require(next.cutoff == 5 && in.size() == 3, "all new packets are in the next batch");
    require(in[0].arrival == 3 && in[0].from == a->id() && std::get<net::Bytes>(in[0].payload) == packet(0x10, 2), "A#1");
    require(in[1].arrival == 4 && in[1].from == b->id() && std::get<net::Bytes>(in[1].payload) == packet(0x11, 2), "B#2");
    require(in[2].arrival == 5 && in[2].from == a->id() && std::get<net::Bytes>(in[2].payload) == packet(0x12, 2), "A#3");
    const auto empty = inbox.take_batch();
    require(empty.events.empty() && empty.cutoff == next.cutoff, "consumed once, cutoff unchanged");
}

CIRCUIT_TEST("admission preserves signed properties and initial client settings") {
    for (const auto protocol : {769, 772}) {
        MemoryNetwork network;
        network.ready_clients = false;
        const auto peer = network.connect(protocol);
        net::Identity identity{"e5c2ef7e-7d4b-4e36-a2ea-ff42fd1bb60c", "Ada", true,
                               {{"textures", "value", "signature"}, {"unsigned", "data", std::nullopt}}};
        network.admit({peer, identity, "fr_fr", 12, 0x42, 0});
        network.admit({peer, {}, {}}); // duplicate configuration acknowledgement
        const auto batch = network.take_batch();
        require(batch.events.size() == 1 && batch.events.front().from == peer->id(), "one join");
        const auto& join = std::get<net::JoinRequest>(batch.events.front().payload);
        require(join.identity.uuid == identity.uuid && join.identity.name == identity.name && join.identity.verified, "identity");
        require(join.identity.properties == identity.properties, "ordered properties with and without a signature");
        require(join.locale == "fr_fr" && join.view_distance == 12 && join.skin_parts == 0x42 && join.main_hand == 0,
                "the client chose a non-default skin mask and the left hand");
    }
}

CIRCUIT_TEST("a leave preserves earlier packets and isolates a reused slot") {
    MemoryNetwork network;
    network.ready_clients = false;
    MemoryOutbox out(network);
    const auto old = joined(network);
    const auto before = old->id();
    network.receive(before, packet(0x01, 2));
    out.send(before, packet(0x02, 1));
    network.leave(before);
    const auto current = joined(network);
    const auto after = current->id();
    require(before.reactor == after.reactor && before.slot == after.slot && before.generation != after.generation, "new generation");
    network.receive(before, packet(0x03, 2));
    network.leave(before);
    network.receive(after, packet(0x04, 2));
    out.kick(before, "stale kick");
    out.flush();
    require(old->closed() && !current->closed() && network.delivered(after).frames.empty(), "old sends and closes stay isolated");

    const auto batch = network.take_batch();
    const auto& events = batch.events;
    require(batch.cutoff == 5 && events.size() == 5, "two joins, two packets, one leave");
    for (std::size_t i = 0; i < events.size(); ++i) require(events[i].arrival == i + 1, "no holes across event kinds");
    require(std::get<net::JoinRequest>(events[0].payload).peer == old, "original join");
    require(events[1].from == before && std::get<net::Bytes>(events[1].payload) == packet(0x01, 2), "packet before close");
    require(events[2].from == before && std::holds_alternative<net::Leave>(events[2].payload), "original leave");
    require(std::get<net::JoinRequest>(events[3].payload).peer == current, "replacement join");
    require(events[4].from == after && std::get<net::Bytes>(events[4].payload) == packet(0x04, 2), "replacement packet only");
}

CIRCUIT_TEST("disconnecting before admission publishes no play events") {
    MemoryNetwork network;
    network.ready_clients = false;
    const auto peer = network.connect();
    network.receive(peer->id(), packet(0x12, 2));
    network.leave(peer->id());
    network.admit({peer, {}, {}});
    const auto batch = network.take_batch();
    require(peer->closed() && batch.events.empty() && batch.cutoff == 0, "unadmitted connection stayed outside play");
}
