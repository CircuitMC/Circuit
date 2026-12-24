// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/respawn.hpp"
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include "../support/net_fakes.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <limits>
#include <stdexcept>

namespace circuit::test {
namespace {

net::ConnId connect_recipient(MemoryNetwork& network, int version) {
    net::JoinRequest j{};
    j.peer = network.connect(version);
    const auto id = j.peer->id();
    network.admit(std::move(j));
    return id;
}

CIRCUIT_TEST("the respawn level sequence is shared while only a portal entry gets the arrival effect") {
    // The two flat-world controls visit the Nether, End and overworld by
    // command, enter a Nether and an End portal, then separately test death.
    // Hash each selected packet with its four-byte big-endian length.
    struct Visit {
        int version;
        view::RespawnLevel state;
        bool portal;
        std::string_view digest;
    };
    constexpr Visit visits[]{
        {769, {{0, -60, 0}, 0, 97, 97, true, 20, false, 0}, false,
         "fd104c13857e545d66fc24eb8dad377150a97e621d4ee2857bab682222f02264"},
        {769, {{0, -60, 0}, 0, 100, 100, true, 20, false, 0}, false,
         "22c186655c5b341690522fafa1f37320aa21ec73ceb7029169ddbcd736abf8b9"},
        {769, {{0, -60, 0}, 0, 104, 104, true, 20, false, 0}, false,
         "deddebc955bf1130f4b4fb553a51c26a85b611b2643d10f65724bdb0b4dca232"},
        {769, {{0, -60, 0}, 0, 222, 222, true, 20, false, 0}, true,
         "cdc2b62fdc338a546f137f903b295c5d7568e92fd541b292991bcf77e40e8258"},
        {769, {{0, -60, 0}, 0, 287, 287, true, 20, false, 0}, true,
         "5879e083a59edd9cf517c6271c52863015e570c3dca2c163dedf444d50f1089c"},
        {769, {{0, -60, 0}, 0, 95, 1, false, 20, false, 0}, false,
         "7611dd8db6742e3ee1eddd043f6fe7dc4c1caa8e87f15beeee3b397ebdc4471a"},
        {772, {{0, -60, 0}, 0, 97, 97, true, 20, false, 0}, false,
         "4999f0586b828256f800c2555f7891fed99963793792e8f12697c197d68758a8"},
        {772, {{0, -60, 0}, 0, 102, 102, true, 20, false, 0}, false,
         "5b4dda24bfba6d9fa16306d79f563217bb37e9cd55527057c83d90226c2e6d58"},
        {772, {{0, -60, 0}, 0, 105, 105, true, 20, false, 0}, false,
         "2e6f93ea925ad08864c296288e1d853755aa5fe28d870cabda357e6bfd13f5fd"},
        {772, {{0, -60, 0}, 0, 165, 165, true, 20, false, 0}, true,
         "ae40e1a57744718ab4d321fbc51156173d5c4ffbedf2115f4553c9d47611b1f1"},
        {772, {{0, -60, 0}, 0, 236, 236, true, 20, false, 0}, true,
         "200fcdb19b183275e8b823472bf746b24cdee60508dc8f63f26431a4a9ea5bf7"},
        {772, {{0, -60, 0}, 0, 97, 2, false, 20, false, 0}, false,
         "ecd2e74a95351728c3e2cf3c5fe0bd5ae6cdc672b956d98f629a5af4798610f1"},
    };
    for (const auto& [version, level, portal, digest] : visits) {
        const server::Wire wire(version);
        MemoryNetwork network(version == 769 ? -1 : 0);
        MemoryOutbox out(network);
        const auto traveler = connect_recipient(network, version);
        const auto observer = connect_recipient(network, version);
        send_respawn_level(wire, traveler, level, out);
        require(out.pending() == 6, "no implicit portal effect or flush");
        if (portal) view::send_portal_effect(wire, traveler, out);
        out.flush();
        require(network.delivered(observer).frames.empty(), "arrival does not broadcast");
        protocol::Writer trace;
        const auto& frames = network.delivered(traveler).frames;
        require(frames.size() == (portal ? 7 : 6), "complete frame group");
        for (const auto& frame : frames) {
            protocol::FrameDecoder decoder;
            decoder.set_compression(network.threshold());
            decoder.feed(frame).value();
            const auto packet = decoder.next().value().value();
            trace.i32(static_cast<std::int32_t>(packet.size())).raw(packet);
        }
        require(storage::sha256_hex(trace.take()) == digest, "full level group, order and selected effect");
    }
}

CIRCUIT_TEST("respawn level validates the whole update and accepts a distinct frozen clock") {
    const server::Wire wire(772);
    MemoryNetwork network;
    MemoryOutbox out(network);
    const auto id = connect_recipient(network, 772);
    const view::RespawnLevel level{{1, 60, -7}, -12, 200, 4, false, 12.5f, true, 3};
    auto rejects = [&](auto change) {
        auto bad = level;
        change(bad);
        try {
            send_respawn_level(wire, id, bad, out);
        } catch (const std::invalid_argument&) {
            require(!out.pending(), "no partial update");
            return;
        }
        require(false, "invalid level accepted");
    };
    rejects([](auto& x) { x.frozen = false; });
    rejects([](auto& x) { x.steps = UINT32_MAX; });
    rejects([](auto& x) { x.tick_rate = std::numeric_limits<float>::quiet_NaN(); });
    rejects([](auto& x) { x.tick_rate = 0; });
    rejects([](auto& x) { x.tick_rate = 10001; });
    rejects([](auto& x) { x.spawn.x = 1 << 25; });
    rejects([](auto& x) { x.spawn.z = -(1 << 25) - 1; });
    send_respawn_level(wire, id, level, out);
    out.flush();
    std::vector<net::Bytes> expected;
    for (const auto& packet : {wire.initialize_border(), wire.set_time(200, 4, false),
                               wire.spawn_position({1, 60, -7}, -12), wire.game_event(13, 0),
                               wire.ticking_state(12.5f, true), wire.ticking_step(3)})
        expected.push_back(protocol::encode_frame(packet, network.threshold()));
    require(network.delivered(id).frames == expected, "caller supplies both clocks and the new shared spawn");
    // The official servers send twelve bits of any height: 2048 as -2048.
    auto distant = level;
    distant.spawn.y = -2049;
    send_respawn_level(wire, id, distant, out);
    out.flush();
    const auto folded = protocol::encode_frame(wire.spawn_position({1, 2047, -7}, -12), network.threshold());
    require(network.delivered(id).frames.size() == 12 && network.delivered(id).frames.at(8) == folded, "a distant height is folded");
}

} // namespace
} // namespace circuit::test
