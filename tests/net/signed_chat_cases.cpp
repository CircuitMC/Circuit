// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/signed_chat.hpp"
#include "../../src/server/wire.hpp"
#include <circuit/protocol/framing.hpp>
#include "../support/check.hpp"
#include "../support/chat_fixture.hpp"
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <algorithm>

namespace circuit::test {
namespace {
using namespace server::signed_chat;
using protocol::Writer;

CIRCUIT_TEST("recipient history checks offsets, hidden messages and the 772 checksum atomically") {
    History h;
    auto first = std::make_shared<Signature>();
    auto second = std::make_shared<Signature>();
    (*second)[255] = std::byte{2};
    require(h.deliver(first) && h.deliver(first) && h.deliver(second), "two distinct signatures");
    require(!h.advance(3) && !h.advance(-1) && !h.apply({0, 1, 0}), "reject impossible positions");
    require(!h.apply({2, 1U << 19, 33}), "invalid byte does not advance history");
    const auto seen = h.apply({2, 1U << 19, 34});
    require(seen && seen->size() == 1 && seen->front() == second, "hide first, acknowledge second");
    require(!h.apply({0, 3U << 18, 0}) && !h.apply({0, 0, 0}), "no changes to fixed positions");
    require(h.deliver(first) && h.advance(1) && h.apply({0, 3U << 18, 0}) == std::vector<Reference>{second, first},
            "separate advance and legacy update");
    require(!h.apply({0, 1U << 20, 0}), "20-bit mask");
    History separate;
    require(separate.apply({0, 0, 1}).has_value() && !separate.apply({1, 0, 0}), "per connection");
}

CIRCUIT_TEST("signed chat preserves the two sequence numbers, timestamp, salt, signature and recipient history") {
    for (int version : {769, 772}) {
        server::Wire wire(version);
        server::Wire::JoinGame join;
        join.secure_chat = true;
        require(wire.join_game(join).back() == std::byte{1}, "login reflects the status flag");
        const protocol::Uuid player{5, 6};
        const auto signature = std::make_shared<Signature>();
        auto previous = std::make_shared<Signature>();
        (*previous)[0] = std::byte{11};
        Delivery delivery{"hello", 4, 9321, -17, signature, {previous}};
        auto name = protocol::nbt::Tag::string("Sender");
        Writer expected;
        expected.varint(wire.ids().id(protocol::State::play, protocol::Bound::clientbound, "player_chat"));
        if (version == 772) expected.varint(12);
        expected.uuid(player).varint(4).boolean(true).raw(*signature).string("hello").i64(9321).i64(-17)
                .varint(1).varint(0).raw(*previous).boolean(false).varint(0).varint(1);
        protocol::nbt::write_network(expected, name);
        expected.boolean(false);
        require(wire.signed_player_chat(player, delivery, 12, name) == expected.bytes(), "complete signed play frame");
        Writer inbound;
        inbound.string("hello").i64(9321).i64(-17).boolean(true).raw(*signature).varint(3).u8(1).u8(2).u8(4);
        if (version == 772) inbound.u8(11);
        protocol::Reader fields(inbound.bytes());
        const auto parsed = wire.parse_play(wire.serverbound(protocol::State::play, "chat"), fields);
        require(parsed && *parsed && !fields.remaining(), "full envelope");
        const auto& message = std::get<server::intent::Chat>(**parsed);
        require(message.envelope && message.envelope->signature && message.envelope->salt == -17 &&
                message.envelope->ack.offset == 3 && message.envelope->ack.mask == 0x040201 &&
                message.envelope->ack.checksum == (version == 772 ? 11 : 0), "ack mask is little endian");
        const Profile profile{{1, 2}, 12345, {std::byte{4}}, {std::byte{5}}};
        const auto update = wire.player_chat_session(player, profile);
        auto packet = protocol::open_packet(update);
        require(packet && packet->fields.u8() == 2 && packet->fields.varint() == 1 &&
                packet->fields.uuid() == player && packet->fields.boolean() == true &&
                read_profile(packet->fields) == profile, "session update carries the signed profile");
    }
}

CIRCUIT_TEST("a profile certificate binds the owner, expiry and key and messages bind the session and index") {
    TestSigner issuer, player;
    const auto now = auth::ChatTrust::Clock::now();
    auth::ChatTrust roots;
    require(!roots.fresh(now) && roots.update(issuer.directory(), now), "read public directory");
    require(!roots.update(R"({"playerCertificateKeys":[]})", now) && roots.fresh(now), "invalid replacement ignored");
    require(!roots.fresh(now + std::chrono::hours(2)), "bounded cache lifetime");
    const protocol::Uuid owner{1, 2};
    Profile profile{{3, 4}, 10000, player.der(), {}};
    const auto binding = Writer().uuid(owner).i64(10000).raw(profile.public_key).take();
    profile.certificate = issuer.sign(EVP_sha1(), binding);
    require(!Chain::start(roots, {2, 2}, profile, 0) && !Chain::start(roots, owner, profile, 10000),
            "different owner and expired certificate");
    // A connected player renews its key long after the last login read
    // the directory.
    auth::ChatTrust old;
    require(old.update(issuer.directory(), now - std::chrono::hours(2)) && !old.fresh(now) &&
            Chain::start(old, owner, profile, 0).has_value(), "the last verified directory stays in force");
    auto chain = Chain::start(roots, owner, profile, 0);
    require(chain.has_value(), "accept signed binding");
    const auto body = Writer().i32(1).uuid(owner).uuid({3, 4}).i32(0).i64(-42).i64(1)
        .i32(3).u8('a').u8(0xc3).u8(0xa9).i32(0).take();
    const auto result = player.sign(EVP_sha256(), body);
    Signature signature;
    std::ranges::copy(result, signature.begin());
    require(!chain->accept("abc", 1234, -42, {}, signature, 1234), "changed text");
    require(chain->accept("aé", 1234, -42, {}, signature, 1234) == 0, "first message uses UTF-8 byte length");
    require(!chain->accept("aé", 1234, -42, {}, signature, 1234), "cannot reuse an earlier message index");
}
} // namespace
} // namespace circuit::test
