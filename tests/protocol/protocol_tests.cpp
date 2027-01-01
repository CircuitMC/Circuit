// SPDX-License-Identifier: AGPL-3.0-only
// Wire codec tests. Expected encodings come from the public protocol
// documentation (minecraft.wiki "Java Edition protocol/Data types" and
// "Packets") and from the encoding definitions themselves.
#include "../support/check.hpp"
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/framing.hpp>
#include <circuit/protocol/nbt.hpp>
#include <circuit/protocol/output_queue.hpp>
#include <circuit/protocol/packets.hpp>
#include <algorithm>
#include <climits>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <set>

using namespace circuit::protocol;
namespace contracts = circuit::contracts;
using circuit::test::require;
using circuit::test::Suite;

namespace {
Bytes hex(std::initializer_list<unsigned> v) {
    Bytes b;
    for (auto x : v) b.push_back(static_cast<std::byte>(x));
    return b;
}
Bytes from_hex(std::string_view text) {
    Bytes b;
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) b.push_back(static_cast<std::byte>(std::stoi(std::string(text.substr(i, 2)), nullptr, 16)));
    return b;
}
// Stacks the official servers sent (tests/fixtures/components), as (command, slot bytes).
std::vector<std::pair<std::string, Bytes>> official_stacks(std::string_view release) {
    std::vector<std::pair<std::string, Bytes>> out;
    std::ifstream in(std::format("{}/tests/fixtures/components/java-{}.tsv", CIRCUIT_SOURCE_DIR, release));
    for (std::string line; std::getline(in, line);) {
        if (line.empty() || line[0] == '#') continue;
        const auto tab = line.find('\t');
        out.emplace_back(line.substr(0, tab), from_hex(line.substr(tab + 1)));
    }
    return out;
}
ComponentContext open_context(std::int32_t protocol) {
    const auto* t = ContentTables::for_protocol(protocol);
    return {t->item_count(), t->block_count(), [](std::string_view) { return std::optional<std::uint32_t>(1u << 16); }};
}
template <class T, class F>
T decode_all(const Bytes& b, F f) {
    Reader r(b);
    auto v = f(r);
    require(v.has_value() && r.remaining() == 0, "decodes completely");
    return *v;
}
} // namespace

int main() {
    Suite suite("protocol_tests");

    suite.run("VarInt and VarLong encodings", [] {
        const std::vector<std::pair<std::int32_t, Bytes>> ints{
            {0, hex({0x00})}, {1, hex({0x01})}, {2, hex({0x02})}, {127, hex({0x7f})}, {128, hex({0x80, 0x01})},
            {255, hex({0xff, 0x01})}, {25565, hex({0xdd, 0xc7, 0x01})}, {2097151, hex({0xff, 0xff, 0x7f})},
            {INT32_MAX, hex({0xff, 0xff, 0xff, 0xff, 0x07})}, {-1, hex({0xff, 0xff, 0xff, 0xff, 0x0f})},
            {INT32_MIN, hex({0x80, 0x80, 0x80, 0x80, 0x08})}};
        for (const auto& [v, bytes] : ints) {
            require(Writer().varint(v).bytes() == bytes, std::format("encode {}", v));
            require(decode_all<std::int32_t>(bytes, [](Reader& r) { return r.varint(); }) == v, std::format("decode {}", v));
            require(varint_size(v) == bytes.size(), "size");
        }
        const std::vector<std::pair<std::int64_t, Bytes>> longs{
            {0, hex({0x00})}, {INT32_MAX, hex({0xff, 0xff, 0xff, 0xff, 0x07})},
            {INT64_MAX, hex({0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f})},
            {-1, hex({0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01})},
            {INT64_MIN, hex({0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01})}};
        for (const auto& [v, bytes] : longs) {
            require(Writer().varlong(v).bytes() == bytes, std::format("encode long {}", v));
            require(decode_all<std::int64_t>(bytes, [](Reader& r) { return r.varlong(); }) == v, "decode long");
        }
        const auto six = hex({0xff, 0xff, 0xff, 0xff, 0xff, 0x01}), wide = hex({0xff, 0xff, 0xff, 0xff, 0x1f}),
                   cut = hex({0x80, 0x80});
        Reader too_long(six), extra_bits(wide), partial(cut);
        require(too_long.varint().error() == CodecError::malformed, "six-byte VarInt rejected");
        require(extra_bits.varint().error() == CodecError::malformed, "bits beyond 32 rejected");
        require(partial.varint().error() == CodecError::incomplete, "partial VarInt");
    });

    suite.run("documented position example", [] {
        // x=18357644, z=-20882616, y=831 (Data types, Position).
        const auto bits = std::string("01000110000001110110001100") + "10110000010101101101001000" + "001100111111";
        const auto expected = static_cast<std::int64_t>(std::stoull(bits, nullptr, 2));
        const WirePosition p{18357644, 831, -20882616};
        require(pack_position(p) == expected, "pack");
        require(unpack_position(expected) == p, "unpack");
        for (const auto q : {WirePosition{-33554432, -2048, -33554432}, WirePosition{33554431, 2047, 33554431}, WirePosition{-1, -1, -1}})
            require(packable(q) && unpack_position(pack_position(q)) == q, "range ends round-trip");
        require(!packable({33554432, 0, 0}) && !packable({0, 2048, 0}), "outside the packed range");
    });

    suite.run("strings and identifiers", [] {
        const std::string emoji = "a\xF0\x9F\x98\x80"; // 1 + 2 UTF-16 units
        require(utf16_units(emoji).value() == 3, "supplementary characters count twice");
        const auto b = Writer().string(emoji, 3).take();
        Reader r(b);
        require(r.string(3).value() == emoji, "round trip at the limit");
        Reader over(b);
        require(over.string(2).error() == CodecError::too_large, "unit limit");
        auto big = Writer().varint(16 * 3 + 1).take();
        big.resize(big.size() + 49, std::byte{'a'});
        Reader bytes_over(big);
        require(bytes_over.string(16).error() == CodecError::too_large, "byte limit checked first");
        for (const char* bad : {"\xC0\x80", "\xED\xA0\x80", "\xF8\x88\x80\x80\x80", "\xE2\x82"}) {
            const std::string s(bad);
            require(!utf16_units(s), std::format("invalid UTF-8 {} rejected", s.size()));
        }
        // A packet of a client is read with U+FFFD for each broken part. Saved
        // text must stay an error, or a damaged world would load unnoticed.
        for (const auto& [broken, repaired] : std::initializer_list<std::pair<const char*, const char*>>{
                 {"a\xFFz", "a\xEF\xBF\xBDz"}, {"\xE2\x82", "\xEF\xBF\xBD"}, {"\xED\xA0\x80", "\xEF\xBF\xBD"},
                 {"\xC0\x80", "\xEF\xBF\xBD\xEF\xBF\xBD"}}) {
            const std::string_view text(broken);
            const auto packet = Writer().varint(5).varint(static_cast<int>(text.size())).raw(as_bytes(text)).take();
            require(open_packet(packet)->fields.string().value() == repaired, "a client's text is repaired");
            const auto rest = std::span<const std::byte>(packet).subspan(1);
            Reader saved(rest);
            require(saved.string().error() == CodecError::malformed, "other text is not");
        }
        require(valid_identifier("minecraft:stone") && valid_identifier("stone") && valid_identifier("a.b-c_d:x/y"), "valid ids");
        require(!valid_identifier("Minecraft:stone") && !valid_identifier("a:") && !valid_identifier("a:b c")
                    && !valid_identifier("a/b:c") && !valid_identifier(""),
                "invalid ids");
        require(Uuid{0x0123456789abcdefULL, 0xfedcba9876543210ULL}.text() == "01234567-89ab-cdef-fedc-ba9876543210", "uuid text");
    });

    suite.run("NBT round trips and limits", [] {
        auto root = nbt::Tag::compound();
        root.set("byte", nbt::Tag::byte(-3));
        root.set("long", nbt::Tag::long_(INT64_MIN));
        root.set("double", nbt::Tag::double_(0.25));
        root.set("text", nbt::Tag::string(std::string("nul\0and \xF0\x9F\x98\x80", 12)));
        root.set("ints", nbt::Tag::int_array({1, -2, 3}));
        root.set("longs", nbt::Tag::long_array({INT64_MAX}));
        auto list = nbt::Tag::list(nbt::TagType::compound);
        list.push(nbt::Tag::compound()).set("k", nbt::Tag::short_(7));
        root.set("list", std::move(list));
        root.set("empty", nbt::Tag::list(nbt::TagType::end));

        Writer w;
        nbt::write_network(w, root);
        Reader r(w.bytes());
        require(nbt::read_network(r).value() == root && r.remaining() == 0, "network round trip");
        Writer named;
        nbt::write_named(named, "Level", root);
        Reader rn(named.bytes());
        std::string name;
        require(nbt::read_named(rn, name).value() == root && name == "Level", "named round trip");
        // Modified UTF-8: U+0000 is two bytes and supplementary characters are surrogate pairs.
        const auto m = nbt::to_modified_utf8(std::string("\0", 1));
        require(m == "\xC0\x80", "modified null");
        require(nbt::to_modified_utf8("\xF0\x9F\x98\x80").size() == 6, "surrogate pair");
        require(nbt::from_modified_utf8(as_bytes("\xED\xA0\xBD\xED\xB8\x80")).value() == "\xF0\x9F\x98\x80", "pair decodes");

        // Truncation anywhere fails cleanly; deep nesting is limited.
        for (std::size_t n = 0; n < w.size(); ++n) {
            Reader t(std::span<const std::byte>(w.bytes()).first(n));
            require(!nbt::read_network(t).has_value(), "truncated input rejected");
        }
        Writer deep;
        deep.u8(9);
        for (int i = 0; i < 600; ++i) deep.u8(9).i32(1);
        deep.u8(0).i32(0);
        Reader dr(deep.bytes());
        require(nbt::read_network(dr).error() == CodecError::too_large, "depth limit");
        Writer huge;
        huge.u8(12).i32(INT32_MAX);
        Reader hr(huge.bytes());
        require(!nbt::read_network(hr).has_value(), "array length beyond the input");
        bool threw = false;
        try {
            auto l = nbt::Tag::list(nbt::TagType::int_);
            l.push(nbt::Tag::byte(1));
        } catch (const std::logic_error&) {
            threw = true;
        }
        require(threw, "list element type enforced");
    });

    suite.run("NBT duplicate checks are optional and local to each compound", [] {
        // Write the entries directly because Tag::set replaces an existing key.
        for (bool named : {false, true}) {
            for (bool nested : {false, true}) {
                for (int repeat : {0, 1, 2}) {
                    Writer w;
                    w.u8(10);
                    if (named) w.u16(0);
                    const auto entry = [&](int value) { w.u8(3).u16(1).u8('x').i32(value); };
                    if (nested) {
                        w.u8(9).u16(1).u8('l').u8(10).i32(2);
                        entry(7);
                        w.u8(0);
                    }
                    entry(1);
                    if (repeat) entry(repeat);
                    w.u8(0);
                    if (nested) w.u8(0);

                    const auto decode = [&](nbt::Limits limits) {
                        Reader r(w.bytes());
                        std::string name;
                        auto result = named ? nbt::read_named(r, name, limits) : nbt::read_network(r, limits);
                        require(!result || r.remaining() == 0, "consumed the complete tag");
                        return result;
                    };
                    const auto ordinary = decode({});
                    require(ordinary.has_value(), "default decoder accepts repeated names");
                    const auto& compound = nested ? ordinary->items().at(0).items().at(1) : *ordinary;
                    require(compound.keys().size() == 1 && compound.find("x") && compound.find("x")->integer() == (repeat ? repeat : 1),
                            "last value wins by default");
                    const auto strict = decode({.reject_duplicate_keys = true});
                    if (repeat)
                        require(!strict && strict.error() == CodecError::malformed, "duplicate key in the same compound");
                    else
                        require(strict == ordinary, "the same key in sibling compounds is valid");
                }
            }
        }
    });

    suite.run("framing with and without compression", [] {
        const auto packet = Writer().varint(0x08).i64(42).take();
        const auto frame = encode_frame(packet);
        FrameDecoder d;
        for (auto byte : frame) {
            require(d.feed(std::span<const std::byte>(&byte, 1)).has_value(), "feed");
        }
        require(d.next().value().value() == packet && !d.next().value().has_value(), "byte-by-byte input");

        Bytes big = Writer().varint(1).take();
        big.resize(1000, std::byte{7});
        FrameDecoder c;
        c.set_compression(256);
        Bytes two = encode_frame(packet, 256);
        const auto compressed = encode_frame(big, 256);
        require(compressed.size() < big.size(), "large packet compressed");
        two.insert(two.end(), compressed.begin(), compressed.end());
        require(c.feed(two).has_value(), "feed");
        require(c.next().value().value() == packet, "small packet stays uncompressed");
        require(c.next().value().value() == big, "large packet inflates");

        const auto reject = [](Bytes frame, std::int32_t threshold, CodecError e, std::string_view what) {
            FrameDecoder f;
            f.set_compression(threshold);
            require(f.feed(frame).has_value(), "feed");
            const auto r = f.next();
            require(!r.has_value() && r.error() == e, what);
        };
        // An uncompressed packet at or above the threshold is malformed.
        Bytes uncompressed_big = Writer().varint(0).take();
        uncompressed_big.insert(uncompressed_big.end(), big.begin(), big.end());
        reject(Writer().varint(static_cast<std::int32_t>(uncompressed_big.size())).raw(uncompressed_big).take(), 256,
               CodecError::malformed, "uncompressed above threshold");
        // A declared size that differs from the stream (a decompression bomb) is malformed.
        const auto deflated = deflate_bytes(big);
        auto lying = Writer().varint(500).raw(deflated).take();
        reject(Writer().varint(static_cast<std::int32_t>(lying.size())).raw(lying).take(), 256, CodecError::malformed,
               "declared size mismatch");
        auto oversized = Writer().varint(9'000'000).raw(deflated).take();
        reject(Writer().varint(static_cast<std::int32_t>(oversized.size())).raw(oversized).take(), 256,
               CodecError::too_large, "uncompressed limit");
        reject(Writer().varint(2097152).take(), -1, CodecError::too_large, "frame limit");
        reject(hex({0x80, 0x80, 0x80, 0x01}), -1, CodecError::too_large, "four-byte frame length");
        // The encoded length, even for a one-byte body, is at most three bytes.
        const auto overlong = hex({0x81, 0x80, 0x80, 0x00, 0x00});
        reject(overlong, -1, CodecError::too_large, "four-byte encoding of one, in one read");
        FrameDecoder split;
        for (std::size_t i = 0; i < 3; ++i) {
            require(split.feed(std::span(overlong).subspan(i, 1)).has_value(), "one more length byte");
            const auto next = split.next();
            if (i < 2) require(next && !*next, "incomplete length");
            else require(!next && next.error() == CodecError::too_large, "reject at the third continuation byte");
        }
        // Recorded with tools/probe/topics/join/inputs.py: frames without a
        // packet are passed over, and some faults have a text of their own.
        for (const std::int32_t threshold : {-1, 256}) {
            FrameDecoder empty;
            empty.set_compression(threshold);
            require(empty.feed(threshold < 0 ? hex({0x00, 0x00}) : hex({0x00, 0x01, 0x00})).has_value(), "feed");
            require(!empty.next().value(), "nothing but empty frames");
            require(empty.feed(encode_frame(packet, threshold)).has_value() && empty.next().value().value() == packet, "the packet behind them");
        }
        const auto fault = [](Bytes frame) {
            FrameDecoder f;
            f.set_compression(256);
            require(f.feed(frame).has_value() && !f.next(), "a fault");
            return f.fault();
        };
        require(fault(hex({0xff, 0xff, 0xff, 0xff, 0x01})) == "io.netty.handler.codec.CorruptedFrameException: length wider than 21-bit", "length");
        const std::string badly = "io.netty.handler.codec.DecoderException: Badly compressed packet - size of ";
        require(fault(hex({0x02, 0x01, 0x78})) == badly + "1 is below server threshold of 256", "a small packet compressed");
        require(fault(Writer().varint(5).varint(9'000'000).u8(0x78).take()) == badly + "9000000 is larger than protocol maximum of 8388608", "a huge one");
        require(fault(Writer().varint(6).varint(400).u8('a').u8('b').u8('c').u8('d').take()) ==
                    "io.netty.handler.codec.DecoderException: java.util.zip.DataFormatException: incorrect header check", "no compressed data");
    });

    suite.run("output frames stay alive until their write completes", [] {
        OutputQueue q;
        q.push(Bytes(100, std::byte{1}));
        q.push(Bytes(50, std::byte{2}));
        require(q.bytes() == 150 && !q.writing(), "two frames wait");
        auto first = q.begin();
        require(first && first->size() == 100 && q.writing() && q.waiting() == 1, "the first frame is active");
        require(!q.begin(), "one write at a time");
        // Normal completion releases the active frame and its bytes.
        q.finish(first);
        require(q.bytes() == 50 && !q.writing(), "first write accounted");
        first.reset();

        // Closing discards the queue while a write is outstanding: the handler
        // still owns the buffer, and its completion changes nothing.
        auto second = q.begin();
        const std::weak_ptr<const Bytes> watch = second;
        const auto* data = second->data();
        q.push(Bytes(10, std::byte{3}));
        q.discard();
        require(q.bytes() == 0 && q.waiting() == 0 && !q.writing(), "queue discarded");
        require(!watch.expired() && watch.lock()->data() == data && watch.lock()->size() == 50,
                "the outstanding write's buffer is unchanged");
        q.finish(second); // a completion already queued before the close
        require(q.bytes() == 0, "a late completion does not underflow the count");
        second.reset();
        require(watch.expired(), "the buffer is released by its handler");

        // A stale completion cannot release a newer active frame.
        q.push(Bytes(7, std::byte{4}));
        auto stale = std::make_shared<const Bytes>(Bytes(7, std::byte{4}));
        auto third = q.begin();
        q.finish(stale);
        require(q.writing() && q.bytes() == 7, "only the active frame's completion counts");
        q.finish(third);
        require(!q.writing() && q.bytes() == 0, "drained");
        q.finish(nullptr);
    });

    suite.run("documented packet ids", [] {
        const auto* ids = PacketIds::for_protocol(772);
        require(ids && ids->documentation_revision() == 3258009, "1.21.8 table");
        require(ids->id(State::handshaking, Bound::serverbound, "intention") == 0x00, "handshake");
        require(ids->id(State::play, Bound::clientbound, "block_update") == 0x08, "block update");
        require(ids->id(State::play, Bound::clientbound, "level_chunk_with_light") == 0x27, "chunk data");
        require(ids->id(State::play, Bound::clientbound, "login") == 0x2b, "play login");
        require(ids->id(State::configuration, Bound::clientbound, "registry_data") == 0x07, "registry data");
        require(ids->name(State::play, Bound::clientbound, 0x08) == "block_update", "reverse lookup");
        require(!ids->find(State::play, Bound::clientbound, "no_such_packet"), "unknown name");
        bool threw = false;
        try {
            (void)ids->id(State::login, Bound::serverbound, "no_such_packet");
        } catch (const std::out_of_range&) {
            threw = true;
        }
        require(threw, "unknown packet fails early");
        require(PacketIds::for_protocol(769)->documentation_revision() == 2938097, "1.21.4 table");
        require(!PacketIds::for_protocol(1), "undocumented protocol");
    });

    suite.run("block-state palette and item ids", [] {
        for (const std::int32_t protocol : {772, 769}) {
            const auto* c = ContentTables::for_protocol(protocol);
            require(c != nullptr, "tables exist");
            // Every state id round-trips through its full notation.
            for (std::int32_t id = 0; id < c->state_count(); ++id) {
                const auto n = c->notation(id);
                require(n && c->state_id(*n) == id, std::format("state {} round trip", id));
            }
            require(!c->state(c->state_count()) && !c->state(-1), "out of range");
        }
        const auto* c = ContentTables::for_protocol(772);
        require(c->state_count() == 27946 && c->state_id("minecraft:air") == 0 && c->state_id("stone") == 1, "air and stone");
        // Default states listed by the dataset.
        require(c->default_state("minecraft:repeater") == 6063 && c->default_state("minecraft:lever") == 5811
                    && c->default_state("minecraft:observer") == 13578,
                "documented defaults");
        require(c->state_id("minecraft:repeater[delay=1,facing=north,locked=false,powered=false]") == 6063, "explicit default");
        require(c->state_id("minecraft:repeater[delay=4,facing=east,locked=false,powered=false]") == 6060 + 63, "last state (true sorts first)");
        require(c->state_id("minecraft:lever[powered=true]") == 5810, "unlisted properties take defaults");
        require(!c->state_id("minecraft:lever[colour=red]") && !c->state_id("minecraft:nonexistent"), "unknown");
        require(c->notation(6063) == "minecraft:repeater[delay=1,facing=north,locked=false,powered=false]", "notation");
        require(c->item_name(0) == "minecraft:air" && c->item_id("minecraft:redstone").has_value()
                    && c->item_id("redstone") == c->item_id("minecraft:redstone"),
                "items");
        require(c->entity_type("minecraft:item").has_value() && c->entity_type("minecraft:player").has_value(), "entity types");
    });

    suite.run("item components the official servers sent read, check and write back", [] {
        for (const auto& [protocol, release] : {std::pair{772, "1.21.8"}, std::pair{769, "1.21.4"}}) {
            const auto& codec = *ComponentCodec::for_protocol(protocol);
            const auto ctx = open_context(protocol);
            std::set<std::uint16_t> types;
            std::map<std::string, contracts::ComponentPatch> by_command;
            const auto stacks = official_stacks(release);
            for (const auto& [command, bytes] : stacks) {
                Reader r(bytes);
                const auto count = r.varint();
                const auto item = r.varint();
                const auto patch = codec.read(r, ctx);
                require(count && item && patch && r.remaining() == 0,
                        std::format("{}: {}: {}", release, command, patch ? "trailing bytes" : patch.error()));
                // The canonical form has the same size and reads back to the same patch.
                Writer w;
                w.varint(*count).varint(*item);
                codec.write(w, patch->damage, patch->rest);
                require(w.size() == bytes.size(), std::format("{}: {}: canonical size", release, command));
                Reader again(w.bytes());
                (void)again.varint();
                (void)again.varint();
                const auto back = codec.read(again, ctx);
                require(back && back->rest == patch->rest && back->damage == patch->damage, "canonical form reads back");
                require(codec.check(patch->rest, ctx).value() == patch->rest, "a canonical patch checks");
                // A stack given twice is the same, whatever order the server sent its maps in.
                if (const auto [it, fresh] = by_command.emplace(command, patch->rest); !fresh)
                    require(it->second == patch->rest, std::format("{}: {}: same stack, same components", release, command));
                for (const auto& a : patch->rest.added()) types.insert(a.type);
                for (const auto t : patch->rest.removed()) types.insert(t);
                if (patch->damage) types.insert(*codec.type_id("damage"));
            }
            require(stacks.size() >= 26, "every recorded stack");
            std::cout << std::format("  {}: {} stacks with {} of {} component types\n", release, stacks.size(), types.size(), codec.type_count());
        }
    });

    suite.run("block property ranges preserve absent lower and upper limits in both item predicates", [] {
        for (auto protocol : {769, 772}) {
            const auto& codec = *ComponentCodec::for_protocol(protocol);
            const auto ctx = open_context(protocol);
            // Observed can_place_on values for composter[level=4]. Only
            // the block id and the fields after the properties vary.
            const std::string prefix = protocol == 769 ? "010102de060101056c6576656c" : "010102e5060101056c6576656c";
            const std::string suffix = protocol == 769 ? "0001" : "000000";
            for (auto name : {"can_place_on", "can_break"}) {
                const auto type = codec.type_id(name).value();
                const auto encode = [&](std::string_view match) {
                    Writer w;
                    w.varint(1).varint(0).varint(type).raw(from_hex(prefix + std::string(match) + suffix));
                    return w.take();
                };
                // Exact 4, inclusive 3..5, >=4, <=4 and the equal-bound
                // range 4..4. Repeat each shape with the other predicate.
                for (auto match : {"010134", "00010133010135", "0001013400", "0000010134", "00010134010134"}) {
                    const auto bytes = encode(match);
                    Reader r(bytes);
                    const auto patch = codec.read(r, ctx);
                    require(patch && !r.remaining(), "consume the complete property range");
                    require(codec.check(patch->rest, ctx).value() == patch->rest, "canonical range");
                    Writer back;
                    codec.write(back, patch->damage, patch->rest);
                    require(back.bytes() == bytes, "range endpoints and presence flags survive a round trip");
                    for (std::size_t size = 0; size < bytes.size(); ++size) {
                        Reader truncated(std::span{bytes}.first(size));
                        require(!codec.read(truncated, ctx), "a truncated predicate is invalid");
                    }
                }
                for (auto match : {"00020133010135", "00010133020135", "0001330135"}) {
                    const auto bytes = encode(match);
                    Reader r(bytes);
                    require(!codec.read(r, ctx), "invalid or omitted range presence flag");
                }
            }
        }
    });

    suite.run("block predicates distinguish the NBT presence flag from the network tag", [] {
        for (auto protocol : {769, 772}) {
            const auto& codec = *ComponentCodec::for_protocol(protocol);
            const auto ctx = open_context(protocol);
            // can_place_on from each server. Empty compound, a byte field,
            // then a second alternative with NBT after an unrestricted field.
            const auto values = protocol == 769
                ? std::vector{"010000010a0001", "0101023100010a0100074578616d706c65010001",
                              "0201023100000000010a0100074578616d706c65010000"}
                : std::vector{"010000010a000000", "0101023100010a0100074578616d706c6501000000",
                              "02010231000000000000010a000000"};
            for (auto name : {"can_place_on", "can_break"}) {
                const auto type = codec.type_id(name).value();
                for (auto value : values) {
                    const auto bytes = from_hex(value);
                    require(codec.canonical_value(type, bytes, ctx) == bytes, "predicate value including its suffix");
                    for (std::size_t size = 0; size < bytes.size(); ++size)
                        require(!codec.canonical_value(type, std::span{bytes}.first(size), ctx), "truncated predicate");
                    for (bool lengths : {false, true}) {
                        if (lengths && protocol == 769) continue;
                        Writer w;
                        w.varint(1).varint(0).varint(type);
                        if (lengths) w.varint(static_cast<std::int32_t>(bytes.size()));
                        w.raw(bytes).u8(42);
                        Reader r(w.bytes());
                        const auto patch = codec.read(r, ctx, lengths);
                        require(patch && r.remaining() == 1 && r.u8() == 42, "read exactly one component");
                        require(codec.check(patch->rest, ctx) == patch->rest, "canonical predicate patch");
                        Writer back, plain;
                        codec.write(back, patch->damage, patch->rest);
                        plain.varint(1).varint(0).varint(type).raw(bytes);
                        require(back.bytes() == plain.bytes(), "network round trip");
                    }
                }
                const std::string suffix = protocol == 769 ? "01" : "0000";
                const auto absent = from_hex("01000000" + suffix);
                require(codec.canonical_value(type, absent, ctx) == absent, "absent NBT");
                for (auto invalid : {"0a00", "020a00", "0100", "010a0100", "010d"})
                    require(!codec.canonical_value(type, from_hex(std::string("010000") + invalid + suffix), ctx),
                            "missing or invalid presence and malformed NBT");
            }
        }
    });

    suite.run("component maps preserve unsigned byte order and repeated entries", [] {
        // Length prefixes participate in the order. For example, 256 starts
        // with 80 02 as a VarInt, which sorts before 255 (ff 01).
        using Properties = std::vector<std::pair<std::string, std::string>>;
        const auto encode = [](const Properties& entries) {
            Writer w;
            w.varint(static_cast<std::int32_t>(entries.size()));
            for (const auto& [key, value] : entries) w.string(key).string(value);
            return w.take();
        };
        const std::string stem(1023, 'x');
        const Properties ordered{{"", ""}, {"a", ""}, {"a", "a"}, {"a", "a"}, {"a", "aa"}, {"a", "ab"},
                                 {"a", stem + "a"}, {"a", stem + "b"}, {"aa", ""}, {std::string(127, 'a'), ""},
                                 {std::string(128, 'a'), ""}, {std::string(256, 'a'), ""}, {std::string(255, 'a'), ""}};
        for (const int protocol : {769, 772}) {
            const auto& codec = *ComponentCodec::for_protocol(protocol);
            const auto ctx = open_context(protocol);
            const auto type = codec.type_id("block_state").value();
            const auto check = [&](const Properties& input, const Properties& expected) {
                const auto actual = codec.canonical_value(type, encode(input), ctx);
                require(actual && *actual == encode(expected), "canonical block state properties");
            };
            check({}, {});
            check(ordered, ordered);
            check(Properties(ordered.rbegin(), ordered.rend()), ordered);
            auto shuffled = ordered;
            std::mt19937 rng(1337);
            for (int i = 0; i < 12; ++i) {
                std::ranges::shuffle(shuffled, rng);
                check(shuffled, ordered);
            }
        }
    });

    suite.run("item components are canonical and checked", [] {
        const auto& codec = *ComponentCodec::for_protocol(772);
        const auto ctx = open_context(772);
        const auto read = [&](const Bytes& b, const ComponentContext& c, bool prefixed = false) {
            Reader r(b);
            auto p = codec.read(r, c, prefixed);
            if (p && r.remaining() != 0) return std::expected<WirePatch, std::string>(std::unexpected("trailing"));
            return p;
        };
        const auto custom_data = *codec.type_id("custom_data"), max_stack = *codec.type_id("max_stack_size"),
                   damage = *codec.type_id("damage"), enchantments = *codec.type_id("enchantments");
        // custom_data {b:1b, a:1b} and max_stack_size 16, in either order.
        const auto compound_ba = hex({0x0A, 0x01, 0x00, 0x01, 'b', 0x01, 0x01, 0x00, 0x01, 'a', 0x01, 0x00});
        Writer one, two;
        one.varint(2).varint(0).varint(custom_data).raw(compound_ba).varint(max_stack).varint(16);
        two.varint(2).varint(0).varint(max_stack).varint(16).varint(custom_data).raw(compound_ba);
        const auto a = read(one.bytes(), ctx), b = read(two.bytes(), ctx);
        require(a && b && a->rest == b->rest && a->rest.typed().max_stack_size == 16, "order does not matter");
        const auto value = a->rest.added()[0].value;
        require(value.size() == compound_ba.size() && std::to_integer<char>(value[4]) == 'a', "compound keys in order");
        // Damage is kept apart and written back among the others.
        Writer d;
        d.varint(2).varint(0).varint(max_stack).varint(1).varint(damage).varint(9);
        const auto with_damage = read(d.bytes(), ctx);
        require(with_damage && with_damage->damage == 9 && with_damage->rest.added().size() == 1, "damage apart");
        Writer back;
        codec.write(back, with_damage->damage, with_damage->rest);
        Writer sorted;
        sorted.varint(2).varint(0).varint(max_stack).varint(1).varint(damage).varint(9);
        require(back.bytes() == sorted.bytes(), "damage in type order");
        // Malformed and refused patches.
        const auto refused = [&](const Writer& w, std::string_view why, const ComponentContext& c, bool prefixed = false) {
            const auto r = read(w.bytes(), c, prefixed);
            require(!r && r.error().find(why) != std::string::npos, std::format("expected `{}`, got `{}`", why, r ? "ok" : r.error()));
        };
        Writer twice, both, unknown, range, too_big;
        twice.varint(2).varint(0).varint(max_stack).varint(2).varint(max_stack).varint(3);
        refused(twice, "given twice", ctx);
        both.varint(1).varint(1).varint(max_stack).varint(2).varint(max_stack);
        refused(both, "added and removed", ctx);
        unknown.varint(1).varint(0).varint(static_cast<std::int32_t>(codec.type_count()));
        refused(unknown, "unknown component type", ctx);
        too_big.varint(1).varint(0).varint(max_stack).varint(100);
        refused(too_big, "outside 1-99", ctx);
        // An enchantment refers to a registry the server must synchronize.
        range.varint(1).varint(0).varint(enchantments).varint(1).varint(0).varint(1);
        refused(range, "enchantment registry", ComponentContext{ctx.items, ctx.blocks, {}});
        require(read(range.bytes(), ctx).has_value(), "with the registry synchronized");
        Writer far;
        far.varint(1).varint(0).varint(enchantments).varint(1).varint(1 << 16).varint(1);
        refused(far, "outside the registry", ctx);
        // Potions are a static registry of 46 entries in both versions.
        const auto none = ComponentContext{ctx.items, ctx.blocks, {}};
        Writer potion, beyond;
        potion.varint(1).varint(0).varint(*codec.type_id("potion_contents")).u8(1).varint(45).u8(0).varint(0).u8(0);
        require(read(potion.bytes(), none).has_value(), "the last potion");
        beyond.varint(1).varint(0).varint(*codec.type_id("potion_contents")).u8(1).varint(46).u8(0).varint(0).u8(0);
        refused(beyond, "potion id 46 outside the registry", none);
        // An enumeration value outside its mapping.
        Writer rarity;
        rarity.varint(1).varint(0).varint(*codec.type_id("rarity")).varint(4);
        refused(rarity, "outside its enumeration", ctx);
        // Length-prefixed values (1.21.5+ creative slots) must use their bytes exactly.
        Writer prefixed, short_value;
        prefixed.varint(1).varint(0).varint(max_stack).varint(1).varint(64);
        require(read(prefixed.bytes(), ctx, true)->rest.typed().max_stack_size == 64, "length-prefixed value");
        short_value.varint(1).varint(0).varint(max_stack).varint(2).varint(64).u8(0);
        refused(short_value, "trailing bytes", ctx, true);
        // Every truncation of a recorded stack is refused.
        for (const auto& [command, bytes] : official_stacks("1.21.8"))
            for (std::size_t n = 2; n < bytes.size(); n += 3) {
                Reader r(std::span<const std::byte>(bytes).first(n));
                (void)r.varint();
                (void)r.varint();
                const auto p = codec.read(r, ctx);
                require(!p || r.remaining() == 0, "a truncated stack never reads with bytes left");
            }
    });

    suite.run("the effects a potion's contents and a suspicious stew name", [] {
        for (const std::int32_t protocol : {769, 772}) {
            const auto& c = *ComponentCodec::for_protocol(protocol);
            const auto patch = [&](std::string_view type, const Writer& w) {
                return contracts::ComponentPatch::make(protocol, {{*c.type_id(type), std::vector<std::byte>(w.bytes().begin(), w.bytes().end())}}, {}, {});
            };
            // Regeneration with a custom color and two effects of its own, the
            // second with a hidden level under it, and no custom name.
            Writer contents;
            contents.boolean(true).varint(31).boolean(true).i32(0xFF0000).varint(2);
            contents.varint(1).varint(2).varint(400).boolean(false).boolean(true).boolean(true).boolean(false);
            contents.varint(18).varint(0).varint(100).boolean(true).boolean(false).boolean(false).boolean(true);
            contents.varint(0).varint(900).boolean(false).boolean(true).boolean(true).boolean(false);
            contents.boolean(false);
            const auto p = patch("potion_contents", contents);
            require(c.potion_of(p) == 31u, "the potion");
            const auto effects = c.potion_effects_of(p);
            require(effects.size() == 2 && effects[0] == ComponentCodec::ItemEffect{1, 2, 400, false, true, true}
                        && effects[1] == ComponentCodec::ItemEffect{18, 0, 100, true, false, false},
                    "its own effects, the hidden level left out");
            Writer stew;
            stew.varint(2).varint(15).varint(100).varint(18).varint(220);
            const auto s = c.stew_effects_of(patch("suspicious_stew_effects", stew));
            require(s.size() == 2 && s[0] == ComponentCodec::ItemEffect{15, 0, 100, false, true, true}
                        && s[1] == ComponentCodec::ItemEffect{18, 0, 220, false, true, true}, "a stew's effects");
            Writer cut;
            cut.varint(2).varint(15);
            require(c.stew_effects_of(patch("suspicious_stew_effects", cut)).empty(), "a cut list reads as none");
            require(c.potion_effects_of({}).empty() && c.stew_effects_of({}).empty(), "none without the component");
        }
    });

    suite.run("1.21.4 saves name enchantments under levels and keep hidden tooltips", [] {
        using nbt::Tag;
        const auto& codec = *ComponentCodec::for_protocol(769);
        auto ctx = open_context(769);
        ctx.name_of = [](std::string_view registry, std::uint32_t id) -> std::optional<std::string_view> {
            if (registry == "enchantment" && id == 7) return "minecraft:efficiency";
            return std::nullopt;
        };
        ctx.id_of = [](std::string_view registry, std::string_view name) -> std::optional<std::uint32_t> {
            if (registry == "enchantment" && name == "minecraft:efficiency") return 7;
            return std::nullopt;
        };
        auto levels = Tag::compound();
        levels.set("minecraft:efficiency", Tag::int_(3));
        for (auto name : {"enchantments", "stored_enchantments"}) {
            const auto type = *codec.type_id(name);
            for (bool shown : {true, false}) {
                auto saved = Tag::compound();
                saved.set("levels", levels);
                if (!shown) saved.set("show_in_tooltip", Tag::boolean(false));
                const auto wire = Writer().varint(1).varint(7).varint(3).boolean(shown).take();
                require(codec.from_save(type, saved, ctx) == wire && codec.to_save(type, wire, ctx) == saved, "tooltip wire bit");
                saved.set("show_in_tooltip", Tag::boolean(shown));
                require(codec.from_save(type, saved, ctx) == wire, "explicit tooltip");
                saved.set("show_in_tooltip", Tag::byte(2));
                require(!codec.from_save(type, saved, ctx), "invalid flag");
                require(!codec.from_save(type, levels, ctx), "refuse 1.21.8 levels on the old version");
                require(!codec.to_save(type, hex({1, 7, 3}), ctx) && !codec.to_save(type, hex({1, 7, 3, 2}), ctx), "missing or invalid wire flag");
            }
            auto invalid = Tag::compound();
            invalid.set("levels", Tag::int_(1));
            require(!codec.from_save(type, invalid, ctx), "levels must be a compound");
            invalid.set("levels", levels);
            require(!codec.from_save(type, invalid, open_context(769)), "missing registry lookup");
            invalid.set("unknown", Tag::byte(0));
            require(!codec.from_save(type, invalid, ctx), "do not discard unknown fields");
        }
    });

    suite.run("1.21.4 stores text as JSON strings and each lore line as a separate text", [] {
        using nbt::Tag;
        const auto& codec = *ComponentCodec::for_protocol(769);
        const auto ctx = open_context(769);
        const auto round_trip = [&](std::string_view name, const Tag& saved) {
            const auto type = *codec.type_id(name);
            const auto wire = codec.from_save(type, saved, ctx);
            require(wire.has_value(), wire ? "" : wire.error());
            require(codec.to_save(type, *wire, ctx) == saved, std::format("{} save round trip", name));
            return *wire;
        };
        Writer expected;
        nbt::write_network(expected, Tag::string("Probe"));
        for (auto name : {"custom_name", "item_name"}) {
            const auto type = *codec.type_id(name);
            require(round_trip(name, Tag::string(R"("Probe")")) == expected.bytes(), "remove the JSON quotes on the wire");
            round_trip(name, Tag::string(R"({"bold":true,"color":"blue","text":"Blue"})"));
            round_trip(name, Tag::string(R"({"extra":[" there"],"text":"Hi"})"));
            round_trip(name, Tag::string(R"("测试 \"title\" \\")"));
            round_trip(name, Tag::string(R"({"clickEvent":{"action":"open_url","value":"https://example.org/a"},"text":"u"})"));
            round_trip(name, Tag::string(R"({"hoverEvent":{"action":"show_text","contents":{"color":"gold","text":"tip"}},"text":"h"})"));
            round_trip(name, Tag::string(R"({"hoverEvent":{"action":"show_entity","contents":{"id":[1,131075,262144,5],"name":"Pig","type":"minecraft:pig"}},"text":"e"})"));
            round_trip(name, Tag::string(R"({"hoverEvent":{"action":"show_item","contents":{"components":{"minecraft:damage":1,"minecraft:max_damage":9,"minecraft:max_stack_size":1},"count":2,"id":"minecraft:stick"}},"text":"i"})"));
            round_trip(name, Tag::string(R"({"shadow_color":-65536,"text":"S"})"));
            round_trip(name, Tag::string(R"({"fallback":"fb","translate":"commands.give.success.single","with":["1","x",5]})"));
            for (const auto* broken : {R"({"clickEvent":{"action":"open_url","value":"x","extra":1},"text":"u"})",
                                       R"({"clickEvent":{"action":"open_file","value":"x"},"text":"u"})",
                                       R"({"hoverEvent":{"action":"show_text","contents":{"unknown":1,"text":"tip"}},"text":"h"})",
                                       R"({"hoverEvent":{"action":"show_item","contents":{"components":{"demo:unknown":1},"id":"minecraft:stick"}},"text":"i"})",
                                       R"({"hoverEvent":{"action":"show_entity","contents":{"id":[1,2],"type":"minecraft:pig"}},"text":"e"})",
                                       R"({"shadow_color":3.5,"text":"S"})", R"({"text":"x","extra":[1]})"})
                require(!codec.from_save(type, Tag::string(broken), ctx), "no partial event or lossy number");
            require(!codec.from_save(type, Tag::string("Probe"), ctx), "unquoted text");
            require(!codec.from_save(type, Tag::string(R"({"text":7})"), ctx), "invalid text");
            require(!codec.from_save(type, Tag::string(R"({"text":"lost","unknown":1})"), ctx), "unsupported text structure");
            require(!codec.from_save(type, Tag::string(R"("\ud800")"), ctx), "unpaired surrogate");
            require(!codec.from_save(type, Tag::compound(), ctx), "save must be a JSON string");
        }
        auto lines = Tag::list(nbt::TagType::string);
        lines.push(Tag::string(R"("note")"));
        lines.push(Tag::string(R"({"color":"blue","italic":false,"text":"Blue"})"));
        const auto lore = round_trip("lore", lines);
        require(lore.front() == std::byte{2}, "wire lore count");
        lines.push(Tag::string("broken"));
        require(!codec.from_save(*codec.type_id("lore"), lines, ctx), "no dropping malformed lines");
        const auto& modern = *ComponentCodec::for_protocol(772);
        require(modern.to_save(*modern.type_id("custom_name"), expected.bytes(), open_context(772)) == Tag::string("Probe"),
                "1.21.8 stores native NBT text");
    });

    suite.run("1.21.4 mirrored save values and supported official component bytes round-trip", [] {
        using nbt::Tag;
        const auto& codec = *ComponentCodec::for_protocol(769);
        const auto ctx = open_context(769);
        std::set<std::string_view> names{"custom_name", "item_name", "lore"};
        const auto check = [&](std::string_view name, const Tag& saved) {
            names.insert(name);
            const auto type = *codec.type_id(name);
            const auto wire = codec.from_save(type, saved, ctx);
            require(wire.has_value(), wire ? "" : wire.error());
            require(codec.to_save(type, *wire, ctx) == saved, std::format("mirrored {}", name));
        };
        auto custom = Tag::compound();
        custom.set("abc", Tag::int_(2));
        check("custom_data", custom);
        require(!codec.from_save(*codec.type_id("custom_data"), Tag::int_(1), ctx), "custom data must be a compound");
        require(!codec.from_save(*codec.type_id("enchantment_glint_override"), Tag::byte(2), ctx), "invalid boolean");
        check("max_stack_size", Tag::int_(12));
        check("max_damage", Tag::int_(560));
        check("item_model", Tag::string("minecraft:sand"));
        check("rarity", Tag::string("rare"));
        check("repair_cost", Tag::int_(3));
        check("enchantment_glint_override", Tag::boolean(true));
        check("map_color", Tag::int_(119));
        check("map_id", Tag::int_(3));
        check("ominous_bottle_amplifier", Tag::int_(3));
        auto dye = Tag::compound(), unbreakable = Tag::compound();
        dye.set("rgb", Tag::int_(123));
        check("dyed_color", dye);
        check("unbreakable", unbreakable);
        dye.set("show_in_tooltip", Tag::boolean(false));
        unbreakable.set("show_in_tooltip", Tag::boolean(false));
        check("dyed_color", dye);
        check("unbreakable", unbreakable);
        require(!codec.from_save(*codec.type_id("dyed_color"), Tag::int_(123), ctx), "1.21.4 dye has tooltip metadata");
        require(!codec.from_save(*codec.type_id("trim"), Tag::compound(), ctx), "unmapped trim refused");
        std::set<std::string_view> observed;
        for (const auto& [command, bytes] : official_stacks("1.21.4")) {
            Reader r(bytes);
            require(r.varint() && r.varint(), "stack header");
            const auto patch = codec.read(r, ctx).value();
            for (const auto& component : patch.rest.added()) {
                const auto name = codec.type_name(component.type);
                if (!names.contains(name)) continue;
                observed.insert(name);
                const auto saved = codec.to_save(component.type, component.value, ctx);
                require(saved && codec.from_save(component.type, *saved, ctx) == component.value, std::format("{}: {}", command, name));
            }
        }
        require(observed.contains("lore") && observed.contains("dyed_color") && observed.contains("item_name"), "official stack coverage");
    });

    suite.run("farm variant components save by name and restore the official slot bytes", [] {
        const auto& codec = *ComponentCodec::for_protocol(772);
        auto ctx = open_context(772);
        // All three registries start with cold. Only resolve the one belonging
        // to this component so a lookup in another animal's registry fails.
        std::string expected_registry;
        ctx.name_of = [&](std::string_view registry, std::uint32_t id) -> std::optional<std::string_view> {
            if (registry == expected_registry && id == 0) return "minecraft:cold";
            return {};
        };
        ctx.id_of = [&](std::string_view registry, std::string_view name) -> std::optional<std::uint32_t> {
            if (registry == expected_registry && name == "minecraft:cold") return 0;
            return {};
        };
        const std::set<std::string_view> variants{"pig/variant", "cow/variant", "chicken/variant"};
        std::set<std::string_view> seen;
        for (const auto& [command, bytes] : official_stacks("1.21.8")) {
            if (!command.contains("chicken/variant")) continue;
            Reader r(bytes);
            require(r.varint() && r.varint(), "stack header");
            const auto patch = codec.read(r, ctx).value();
            for (const auto& part : patch.rest.added()) {
                const auto key = codec.type_name(part.type);
                if (!variants.contains(key)) continue;
                expected_registry = key;
                std::ranges::replace(expected_registry, '/', '_');
                const auto saved = codec.to_save(part.type, part.value, ctx);
                require(saved && *saved == nbt::Tag::string("minecraft:cold") &&
                        codec.from_save(part.type, *saved, ctx) == part.value, std::string(key));
                seen.insert(key);
            }
        }
        require(seen == variants, "the three farm variants");
        for (const auto key : variants)
            require(!ComponentCodec::for_protocol(769)->type_id(key), "no farm variant component in 1.21.4");
    });

    suite.run("save forms name registry entries", [] {
        const auto& codec = *ComponentCodec::for_protocol(772);
        auto ctx = open_context(772);
        const std::vector<std::string> enchantments{"minecraft:mending", "minecraft:sharpness"};
        ctx.name_of = [&](std::string_view registry, std::uint32_t id) -> std::optional<std::string_view> {
            if (registry == "enchantment" && id < enchantments.size()) return enchantments[id];
            if (registry == "trim_material" && id == 0) return "minecraft:gold";
            if (registry == "trim_pattern" && id == 0) return "minecraft:coast";
            return std::nullopt;
        };
        ctx.id_of = [&](std::string_view registry, std::string_view name) -> std::optional<std::uint32_t> {
            if (registry == "enchantment")
                for (std::uint32_t i = 0; i < enchantments.size(); ++i)
                    if (enchantments[i] == name) return i;
            if ((registry == "trim_material" && name == "minecraft:gold") || (registry == "trim_pattern" && name == "minecraft:coast")) return 0;
            return std::nullopt;
        };
        auto levels = nbt::Tag::compound();
        levels.set("minecraft:sharpness", nbt::Tag::int_(5));
        levels.set("minecraft:mending", nbt::Tag::int_(1));
        const auto type = *codec.type_id("enchantments");
        const auto value = codec.from_save(type, levels, ctx);
        require(value.has_value(), value ? "" : value.error());
        const auto back = codec.to_save(type, *value, ctx).value();
        require(back.find("minecraft:sharpness")->integer() == 5 && back.find("minecraft:mending")->integer() == 1, "levels round-trip");
        auto unknown = levels;
        unknown.set("minecraft:nonsense", nbt::Tag::int_(1));
        require(!codec.from_save(type, unknown, ctx).has_value(), "unknown enchantment");
        auto none = ctx;
        none.synced = [](std::string_view r) -> std::optional<std::uint32_t> { return r == "enchantment" ? std::nullopt : std::optional(64u); };
        require(codec.from_save(type, levels, none).error().find("not synchronized") != std::string::npos, "without the registry");
        auto trim = nbt::Tag::compound();
        trim.set("material", nbt::Tag::string("minecraft:gold"));
        trim.set("pattern", nbt::Tag::string("minecraft:coast"));
        const auto t = codec.from_save(*codec.type_id("trim"), trim, ctx).value();
        require(codec.to_save(*codec.type_id("trim"), t, ctx).value() == trim, "trim round-trips");
        // A smithing table's trim, set on a stack with other components and
        // replacing its trim; on both protocols (1.21.4's tooltip flag shown).
        for (const std::int32_t protocol : {769, 772}) {
            const auto& c = *ComponentCodec::for_protocol(protocol);
            auto pctx = open_context(protocol);
            pctx.name_of = ctx.name_of;
            pctx.id_of = ctx.id_of;
            const auto made = c.enchanted(std::vector<std::pair<std::uint32_t, std::int32_t>>{{1, 5}}, pctx);
            require(made.has_value(), std::format("{}: {}", protocol, made ? "" : made.error()));
            const auto& enchanted = *made;
            const auto trimmed = c.with_trim(enchanted, 0, 0, pctx);
            require(trimmed.has_value(), trimmed ? "" : trimmed.error());
            require(trimmed->added().size() == 2 && c.enchantment_level(*trimmed, 1) == 5, std::format("{}: the enchantment kept", protocol));
            const auto trim_type = *c.type_id("trim");
            const auto it = std::ranges::find(trimmed->added(), trim_type, &circuit::contracts::ComponentPatch::Added::type);
            // Both holders as references to entry 0 (id + 1), then 1.21.4's flag.
            const std::vector<std::byte> expected = protocol == 769 ? std::vector{std::byte{1}, std::byte{1}, std::byte{1}}
                                                                    : std::vector{std::byte{1}, std::byte{1}};
            require(it != trimmed->added().end() && it->value == expected, std::format("{}: the trim's value", protocol));
            const auto again = c.with_trim(*trimmed, 0, 0, pctx);
            require(again.has_value() && *again == *trimmed, std::format("{}: the same trim again changes nothing", protocol));
            // A grindstone's rewrite: the enchantments replaced, a repair cost
            // set, the trim kept; none left means no component (unless kept empty).
            require((c.enchantments_of(*trimmed, false) == std::vector<std::pair<std::uint32_t, std::int32_t>>{{1, 5}}),
                    std::format("{}: the enchantments read", protocol));
            const std::vector<std::pair<std::uint32_t, std::int32_t>> kept{{0, 1}};
            const auto ground = c.with_enchantments(*trimmed, false, kept, false, 1, pctx);
            require(ground.has_value() && c.enchantments_of(*ground, false) == kept && ground->added().size() == 3,
                    std::format("{}: enchantments, repair cost and trim", protocol));
            const auto bare = c.with_enchantments(*ground, false, {}, false, 0, pctx);
            require(bare.has_value() && bare->added().size() == 1 && c.enchantments_of(*bare, false).empty(),
                    std::format("{}: only the trim is left", protocol));
            // A loom's layer on top of a banner's: count, then pattern and color.
            const auto layered = c.with_banner_layer(contracts::ComponentPatch{}, 3, 14, pctx);
            const auto twice = layered ? c.with_banner_layer(*layered, 5, 11, pctx) : layered;
            const auto layers_type = *c.type_id("banner_patterns");
            require(twice.has_value() && twice->added().size() == 1 && twice->added()[0].type == layers_type &&
                        twice->added()[0].value == std::vector{std::byte{2}, std::byte{4}, std::byte{14}, std::byte{6}, std::byte{11}},
                    std::format("{}: two banner layers", protocol));
            const auto stored = c.with_enchantments(contracts::ComponentPatch{}, true, {}, true, 0, pctx);
            require(stored.has_value() && stored->added().size() == 1 && c.enchantments_of(*stored, true).empty(),
                    std::format("{}: an empty stored list kept", protocol));
            // A bottle's potion: present, then id; no color, effects or name.
            const auto water = c.with_potion(contracts::ComponentPatch{}, 0, pctx);
            const auto potion_type = *c.type_id("potion_contents");
            require(water.has_value() && water->added().size() == 1 && water->added()[0].type == potion_type &&
                        water->added()[0].value == std::vector{std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}} &&
                        c.potion_of(*water) == 0u,
                    std::format("{}: a water bottle", protocol));
            const auto infested = c.with_potion(*trimmed, 45, pctx);
            const auto rebrewed = infested ? c.with_potion(*infested, 3, pctx) : infested;
            require(rebrewed.has_value() && c.potion_of(*rebrewed) == 3u && rebrewed->added().size() == 3 && !c.potion_of(*trimmed),
                    std::format("{}: the potion replaced, the other components kept", protocol));
            // Fireworks: a star's explosion (shape, colors, fade colors, trail,
            // twinkle), its fade colors set, and a rocket holding the stars'
            // explosions in order (a plain star's none).
            const auto b = [](std::initializer_list<int> v) {
                std::vector<std::byte> out;
                for (const auto x : v) out.push_back(static_cast<std::byte>(x));
                return out;
            };
            const std::vector<std::int32_t> red{0xB3312C}, lime{0x41CD34};
            const auto star = c.firework_star(1, red, true, false, pctx);
            const auto explosion_type = *c.type_id("firework_explosion");
            const auto ball = b({1, 1, 0x00, 0xB3, 0x31, 0x2C, 0, 1, 0});
            require(star.has_value() && star->added().size() == 1 && star->added()[0].type == explosion_type && star->added()[0].value == ball,
                    std::format("{}: a star", protocol));
            const auto faded = c.with_fade_colors(*star, lime, pctx);
            const auto faded_ball = b({1, 1, 0x00, 0xB3, 0x31, 0x2C, 1, 0x00, 0x41, 0xCD, 0x34, 1, 0});
            require(faded.has_value() && faded->added().size() == 1 && faded->added()[0].value == faded_ball, std::format("{}: its fade", protocol));
            const auto refaded = c.with_fade_colors(*faded, red, pctx);
            require(refaded.has_value() && refaded->added()[0].value == b({1, 1, 0x00, 0xB3, 0x31, 0x2C, 1, 0x00, 0xB3, 0x31, 0x2C, 1, 0}),
                    std::format("{}: the fade replaced", protocol));
            const auto plain = c.with_fade_colors(contracts::ComponentPatch{}, lime, pctx);
            require(plain.has_value() && plain->added().size() == 1 && plain->added()[0].value == b({0, 0, 1, 0x00, 0x41, 0xCD, 0x34, 0, 0}),
                    std::format("{}: a plain star's fade", protocol));
            const std::vector stars{*star, contracts::ComponentPatch{}, *faded};
            const auto rocket = c.firework_rocket(2, stars, pctx);
            auto expected_rocket = b({2, 2});
            expected_rocket.insert(expected_rocket.end(), ball.begin(), ball.end());
            expected_rocket.insert(expected_rocket.end(), faded_ball.begin(), faded_ball.end());
            require(rocket.has_value() && rocket->added().size() == 1 && rocket->added()[0].type == *c.type_id("fireworks") &&
                        rocket->added()[0].value == expected_rocket,
                    std::format("{}: a rocket with two explosions", protocol));
            // Book cloning: a signed book's generation read and set, its title,
            // author, pages and other components kept.
            const std::vector<std::string> pages{"the original"};
            const auto signed_book = c.signed_book(*trimmed, pages, "Copied", "alice", pctx);
            require(signed_book.has_value() && c.book_generation(*signed_book) == 0 && !c.book_generation(*trimmed),
                    std::format("{}: a signed book's generation", protocol));
            const auto copied = c.with_book_generation(*signed_book, 1, pctx);
            require(copied.has_value() && c.book_generation(*copied) == 1 && copied->added().size() == signed_book->added().size()
                        && c.book_pages_of(*copied) == 1 && c.with_book_generation(*copied, 0, pctx) == signed_book,
                    std::format("{}: a copy's generation", protocol));
            require(!c.with_book_generation(*trimmed, 1, pctx), std::format("{}: no written book content", protocol));
            // A filtered title (as a client's filtering may give it): kept with
            // the rest of the content.
            const auto filtered_book = [&](std::int32_t generation) {
                Writer w;
                w.string("Copied").boolean(true).string("C*pied").string("alice").varint(generation).varint(1);
                nbt::write_network(w, nbt::Tag::string("the original"));
                w.boolean(false).boolean(true);
                return w.take();
            };
            const auto written_type = *c.type_id("written_book_content");
            const auto filtered = contracts::ComponentPatch::make(protocol, {{written_type, filtered_book(0)}}, {}, {});
            const auto filtered_copy = c.with_book_generation(filtered, 1, pctx);
            require(c.book_generation(filtered) == 0 && filtered_copy.has_value() && filtered_copy->added().size() == 1
                        && filtered_copy->added()[0].value == filtered_book(1),
                    std::format("{}: a filtered title kept", protocol));
            // A decorated pot's decorations: four plain item ids; tipped
            // arrows: a potion's contents copied, none without.
            const auto pot = c.pot_decorations(std::array<std::uint16_t, 4>{10, 20, 10, 30}, pctx,
                                               [](std::uint16_t item) { return std::optional<std::int32_t>(item + 1000); });
            require(pot.has_value() && pot->added().size() == 1 && pot->added()[0].type == *c.type_id("pot_decorations")
                        && pot->added()[0].value == b({4, 0xF2, 0x07, 0xFC, 0x07, 0xF2, 0x07, 0x86, 0x08}),
                    std::format("{}: a pot's decorations", protocol));
            require(!c.pot_decorations(std::array<std::uint16_t, 4>{1, 2, 3, 4}, pctx, [](std::uint16_t) { return std::optional<std::int32_t>{}; }),
                    std::format("{}: an item without an id", protocol));
            const auto tipped = c.with_component_from(contracts::ComponentPatch{}, *rebrewed, "potion_contents");
            require(tipped.has_value() && tipped->added().size() == 1 && c.potion_of(*tipped) == 3u, std::format("{}: the potion's contents", protocol));
            const auto none = c.with_component_from(contracts::ComponentPatch{}, *trimmed, "potion_contents");
            require(none.has_value() && none->empty(), std::format("{}: no contents", protocol));
        }
    });

    suite.run("random input never escapes its bounds", [] {
        std::mt19937_64 rng(1234);
        for (int round = 0; round < 3000; ++round) {
            Bytes b(rng() % 64);
            for (auto& x : b) x = static_cast<std::byte>(rng());
            FrameDecoder d;
            d.set_compression(round % 2 ? 64 : -1);
            if (!d.feed(b)) continue;
            for (int i = 0; i < 8; ++i) {
                const auto r = d.next();
                if (!r || !r->has_value()) break;
            }
            Reader r1(b);
            (void)nbt::read_network(r1);
            Reader r2(b);
            for (int i = 0; i < 8 && r2.remaining(); ++i) {
                if (!r2.string(16) && !r2.varint()) break;
            }
            Reader r3(b);
            (void)r3.length(1000, 4);
        }
    });

    return suite.finish();
}
