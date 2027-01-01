// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/refusal.hpp"

namespace circuit::test::avatar {
namespace {
// Payloads checked against PrismarineJS minecraft-protocol 1.68.0. Signature
// bytes are opaque to the local command path and do not establish identity.
Bytes signed_command(const Host& h, bool arguments) {
    auto packet = h.play("chat_command_signed");
    if (arguments) {
        packet.string("gamerule keepInventory false").i64(0x0102030405060708).i64(-1234).varint(2);
        packet.string("target").raw(Bytes(256, std::byte{0x11}));
        packet.string("message").raw(Bytes(256, std::byte{0xa5}));
        packet.varint(130).u8(0x9a).u8(0xbc).u8(3);
        if (h.bundle.protocol == 772) packet.u8(0xf7);
    } else {
        packet.string("gamerule keepInventory true").i64(0).i64(0).varint(0);
        packet.varint(0).u8(0).u8(0).u8(0);
        if (h.bundle.protocol == 772) packet.u8(0);
    }
    return packet.take();
}

CIRCUIT_TEST("signed commands with valid payloads still require local command permission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (bool enabled : {false, true}) {
            Host h(version, player_rules, nullptr, 0, enabled);
            h.join();
            h.tick();
            h.selected({});
            for (bool arguments : {false, true}) {
                h.input(signed_command(h, arguments));
                h.command("gamerule keepInventory");
                h.tick();
                const auto stored = h.engine->dump().game_rules;
                require(h.sessions.find(h.id) && stored.contains("keepInventory") == (enabled && !arguments),
                        "only enabled commands change the stored value");
                const auto messages = h.selected({h.packet("system_chat")});
                require(messages.size() == (enabled ? 2u : 0u), "one reply each for signed set and unsigned query");
                if (enabled) {
                    protocol::Reader reply(messages.back());
                    require(reply.varint() == h.packet("system_chat"), "system reply");
                    const auto tag = protocol::nbt::read_network(reply).value();
                    const auto* values = tag.find("with");
                    require(values && values->items().size() == 2 &&
                            values->items()[1].text() == (arguments ? "false" : "true"), "query sees the signed set");
                }
            }
        }
    }
}

void check_bad_command(bool trailing) {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.selected({});
        auto body = signed_command(h, false);
        if (trailing) body.push_back(std::byte{0});
        else body.pop_back();
        h.input(std::move(body));
        h.tick();
        require(!h.engine->dump().game_rules.contains("keepInventory"), "malformed signed command changed the world");
        require(!h.sessions.find(h.id) && h.network.delivered(h.id).kicked ==
                    (trailing ? server::refusal::generic(server::refusal::oversized("play", "chat_command_signed", 1)) :
                                server::refusal::generic(server::refusal::undecodable("chat_command_signed"))),
                "malformed signed command closes the session");
    }
}

CIRCUIT_TEST("signed commands cannot execute with a truncated acknowledgement") { check_bad_command(false); }
CIRCUIT_TEST("signed commands cannot execute with trailing bytes") { check_bad_command(true); }

CIRCUIT_TEST("signed commands reject every incomplete prefix and malformed lengths") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, player_rules);
        const auto rejects = [&](std::span<const std::byte> packet) {
            auto parsed = protocol::open_packet(packet).value();
            return !h.wire.parse_play(parsed.id, parsed.fields);
        };
        for (bool arguments : {false, true}) {
            const auto bytes = signed_command(h, arguments);
            for (std::size_t n = 1; n < bytes.size(); ++n)
                require(rejects(std::span(bytes).first(n)), std::format("{} accepted a {} byte prefix", version, n));
        }
        const auto header = [&] {
            auto packet = h.play("chat_command_signed");
            packet.string("gamerule keepInventory true").i64(0).i64(0);
            return packet;
        };
        const std::size_t tail = h.bundle.protocol == 772 ? 4 : 3;
        const Bytes signature_and_update(256 + 1 + tail);
        require(rejects(header().varint(-1).raw(Bytes(1 + tail)).take()), "negative argument count");
        require(rejects(header().varint(INT32_MAX).take()), "argument count exceeds the packet");
        require(rejects(header().varint(1).varint(-1).raw(signature_and_update).take()), "negative name length");
        // Official servers repair text that is not UTF-8 (join/inputs).
        require(!rejects(header().varint(1).varint(1).u8(0xff).raw(signature_and_update).take()), "a name that is not UTF-8");
        require(rejects(header().varint(0).varint(-1).raw(Bytes(tail)).take()), "negative message count");
    }
}
} // namespace
} // namespace circuit::test::avatar
