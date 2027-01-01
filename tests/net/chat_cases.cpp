// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <circuit/net/link.hpp>
#include <circuit/protocol/framing.hpp>

namespace {
using namespace circuit;
using namespace circuit::test;
using protocol::Writer;
namespace input = server::intent;

auto decode(const server::Wire& wire, std::span<const std::byte> bytes) {
    auto packet = protocol::open_packet(bytes).value();
    auto result = wire.parse_play(packet.id, packet.fields);
    // The session refuses what is left over and names its size.
    if (result && packet.fields.remaining()) result = std::unexpected(protocol::CodecError::malformed);
    return result;
}

Writer message(const server::Wire& wire, std::string_view text) {
    Writer w;
    w.varint(wire.serverbound(protocol::State::play, "chat")).string(text).i64(1700000000001).i64(11001);
    return w;
}

CIRCUIT_TEST("offline chat requires a complete message envelope before dispatch") {
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        for (bool signature : {false, true}) {
            auto w = message(wire, "text");
            w.boolean(signature);
            if (signature) w.raw(protocol::Bytes(256, std::byte{7}));
            w.varint(0).u8(0).u8(0).u8(0);
            if (version == 772) w.u8(1);
            const std::span<const std::byte> raw(w.bytes());
            for (std::size_t n = 1; n < raw.size(); ++n) {
                const auto result = decode(wire, raw.first(n));
                require(!result && result.error() == protocol::CodecError::incomplete, "truncated message");
            }
            require(decode(wire, raw).has_value(), "complete message");
            require(!decode(wire, w.u8(0).bytes()), "extra chat bytes");
        }
        require(!decode(wire, message(wire, "x").u8(2).bytes()), "invalid signature flag");
    }
}

CIRCUIT_TEST("offline chat settings keep visibility independent of filtering and listing") {
    const input::ClientInformation old{0, 1};
    require(old.chat_visibility == 0 && net::JoinRequest{}.chat_visibility == 0, "full chat by default");
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        for (int visibility : {0, 1, 2}) for (bool filter : {false, true}) {
            const auto bytes = Writer().varint(wire.serverbound(protocol::State::play, "client_information"))
                .string("en_us").i8(4).varint(visibility).boolean(true).u8(127).varint(1)
                .boolean(filter).boolean(!filter).varint(0).take();
            const auto settings = std::get<input::ClientInformation>(decode(wire, bytes).value().value());
            require(settings.chat_visibility == visibility && settings.allow_server_listings == !filter &&
                    settings.view_distance == 4, "preserve the active visibility");
        }
    }
}

CIRCUIT_TEST("offline chat distinguishes command text, signatures and empty history acknowledgements") {
    const input::Chat old{"text"};
    require(!old.has_signature && old.valid_empty_ack, "a plain message needs no acknowledgement");
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto plain = [&](std::string_view text, bool sign, int offset, int bit, int checksum) {
            auto w = message(wire, text);
            w.boolean(sign);
            if (sign) w.raw(protocol::Bytes(256, std::byte{8}));
            w.varint(offset).u8(bit == 0).u8(bit == 8).u8(bit == 16);
            if (version == 772) w.u8(static_cast<std::uint8_t>(checksum));
            return decode(wire, w.bytes());
        };
        for (const bool sign : {false, true}) {
            for (const int checksum : {0, 1, 2}) {
                const auto result = plain("/difficulty", sign, 0, -1, checksum);
                const auto& chat = std::get<input::Chat>(result.value().value());
                require(chat.text == "/difficulty" && chat.has_signature == sign &&
                        chat.valid_empty_ack == (version == 769 || checksum != 2), "chat is not a slash command");
            }
        }
        for (int bit : {0, 8, 16})
            require(!std::get<input::Chat>(plain("", false, 0, bit, 0).value().value()).valid_empty_ack, "unexpected bit");
        require(!std::get<input::Chat>(plain("", false, 1, -1, 0).value().value()).valid_empty_ack, "unknown prior message");
        require(!plain("x", false, -1, -1, 0), "negative offset");
        const auto command = Writer().varint(wire.serverbound(protocol::State::play, "chat_command")).string("difficulty").take();
        require(std::get<input::Command>(decode(wire, command).value().value()).text == "difficulty", "separate command");
        const auto limit = std::string(254, 'x') + "\xf0\x9f\x9a\x8b";
        require(std::get<input::Chat>(plain(limit, false, 0, -1, 0).value().value()).text == limit, "256 UTF-16 units");
        require(!plain(limit + "x", false, 0, -1, 0), "too many UTF-16 units");
    }
}

CIRCUIT_TEST("offline chat encodes the supplied broadcast time and release specific recipient index") {
    constexpr protocol::Uuid uuid{1, 2};
    constexpr std::int64_t timestamp = 1700000000001;
    const auto display = protocol::nbt::Tag::string("Ada");
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        Writer expected;
        expected.varint(version == 769 ? 0x3b : 0x3a);
        if (version == 772) expected.u8(0xac).u8(0x02); // 300
        expected.i64(1).i64(2).u8(0).u8(0).string(" hello ").i64(timestamp).i64(0)
                .u8(0).u8(0).u8(0).u8(1).u8(8).u16(3).u8('A').u8('d').u8('a').u8(0);
        const auto bytes = wire.player_chat(uuid, " hello ", display, timestamp, 300);
        require(bytes == expected.bytes(), "unsigned offline envelope and network name");
        require((wire.player_chat(uuid, " hello ", display, timestamp, 0) == bytes) == (version == 769),
                "only the later protocol sends an index");
        bool refused = false;
        try {
            wire.player_chat(uuid, std::string(257, 'a'), display, timestamp, 0);
        } catch (const std::length_error&) {
            refused = true;
        }
        require(refused, "outbound message length bound");
    }
}
} // namespace
