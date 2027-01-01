// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/wire.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <stdexcept>

namespace circuit::test {
namespace {
using protocol::Reader;
using protocol::Writer;
using server::Wire;

CIRCUIT_TEST("completion requests preserve the transaction and read one complete UTF-8 command prefix") {
    for (int version : {769, 772}) {
        const Wire wire(version, {});
        const auto packet = version == 769 ? 0x0d : 0x0e;
        require(wire.is_completion(packet) && !wire.is_completion(packet - 1) && !wire.is_completion(packet + 1),
                "request ids differ between versions");
        const auto text = "/bossbar set lane:雪";
        const auto data = Writer{}.varint(331).string(text).take();
        Reader fields(data);
        const auto request = wire.read_completion(fields);
        require(request && request->transaction == 331 && request->text == text && !fields.remaining(), "query identity");
        for (std::size_t n = 0; n != data.size(); ++n) {
            Reader partial(std::span{data}.first(n));
            require(!wire.read_completion(partial), "truncation");
        }
        const auto extra = Writer{}.raw(data).u8(0).take();
        Reader trailer(extra);
        require(wire.read_completion(trailer) && trailer.remaining() == 1, "the session refuses what is left");
        const auto bad = Writer{}.varint(0).varint(1).u8(0xff).take();
        Reader invalid(bad);
        require(!wire.read_completion(invalid), "invalid string");
        // The packets of a client are repaired instead (join/inputs).
        Reader repaired(bad, true);
        require(wire.read_completion(repaired).has_value(), "repaired string");
        const auto empty = Writer{}.varint(-1).string("").take();
        Reader blank(empty);
        auto id = wire.read_completion(blank);
        require(id && id->transaction == -1 && id->text.empty(), "transaction is opaque");
    }
}

CIRCUIT_TEST("completion responses return one shared range and omit the tooltip on each literal") {
    for (int version : {769, 772}) {
        const Wire wire(version, {});
        const std::string id(1, version == 769 ? '\x10' : '\x0f');
        const auto check = [&](const auto& packet, std::string_view body) {
            const auto expected = protocol::as_bytes(body);
            require(packet.size() == body.size() + 1 && packet.front() == protocol::as_bytes(id).front() &&
                        std::equal(expected.begin(), expected.end(), packet.begin() + 1), "observed response bytes");
        };
        check(wire.suggestions(319, 0, 0, {}), {"\xbf\x02\0\0\0", 5});
        constexpr std::array<std::string_view, 2> names{"lane:clock", "lane:world/day"};
        constexpr char response[] = "\xcb\x02\x0d\x02\x02\x0a" "lane:clock" "\0\x0e" "lane:world/day" "\0";
        check(wire.suggestions(331, 13, 2, names), {response, sizeof(response) - 1});
        const auto bad = [&](int start, int length) {
            try { (void)wire.suggestions(1, start, length, names); }
            catch (const std::invalid_argument&) { return true; }
            return false;
        };
        require(bad(-1, 1) && bad(0, -1) && bad(1, 32767) && bad(std::numeric_limits<int>::max(), 10),
                "unrepresentable replacement");
        const std::string long_name(32768, 'z');
        const std::array<std::string_view, 1> oversize{long_name};
        bool rejected{};
        try { (void)wire.suggestions(1, 0, 0, oversize); }
        catch (const std::length_error&) { rejected = true; }
        require(rejected, "overlong suggestion");
    }
}

CIRCUIT_TEST("completion tooltips accompany only their own matches and count against the frame budget") {
    using protocol::nbt::Tag;
    for (int version : {769, 772}) {
        const Wire wire(version, {});
        auto tip = Tag::compound();
        tip.set("translate", Tag::string("argument.entity.selector.allPlayers"));
        constexpr std::array<std::string_view, 2> names{"@a", "alice"};
        const std::array<const Tag*, 2> tips{&tip, nullptr};
        const auto packet = wire.suggestions(761, 32, 0, names, tips);
        constexpr char body[] = "\xf9\x05\x20\x00\x02\x02@a\x01\x0a\x08\x00\x09translate\x00\x23"
                                "argument.entity.selector.allPlayers\x00\x05" "alice\x00";
        const auto expected = protocol::as_bytes({body, sizeof(body) - 1});
        require(packet.size() == expected.size() + 1 && std::to_integer<int>(packet[0]) == (version == 769 ? 16 : 15)
                && std::equal(expected.begin(), expected.end(), packet.begin() + 1), "observed mixed response");
        const std::array<const Tag*, 2> absent{};
        require(wire.suggestions(1, 2, 3, names, absent) == wire.suggestions(1, 2, 3, names),
                "null tooltip entries preserve the literal encoding");
        bool mismatch{};
        try { (void)wire.suggestions(1, 2, 3, names, std::span{tips}.first(1)); }
        catch (const std::invalid_argument&) { mismatch = true; }
        require(mismatch, "reject a partial tooltip list");
        const auto huge = Tag::string(std::string(32767, 't'));
        std::array<const Tag*, 70> tooltips;
        tooltips.fill(&huge);
        std::array<std::string_view, 70> short_names;
        short_names.fill("x");
        bool oversized{};
        try { (void)wire.suggestions(3, 0, 0, short_names, tooltips); }
        catch (const std::length_error&) { oversized = true; }
        require(oversized, "text component bytes count toward the aggregate limit");
    }
}
} // namespace
} // namespace circuit::test
