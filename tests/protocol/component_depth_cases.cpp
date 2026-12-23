// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>
#include <string>

namespace circuit::test {
namespace {

// A 1.21.8 block predicate whose exact component matcher holds another
// block predicate, `depth` times. Six bytes open a level and one closes it.
protocol::Bytes nested(const protocol::ComponentCodec& codec, std::string_view name, int depth) {
    protocol::Writer w;
    for (int i = 0; i < depth; ++i) w.varint(1).u8(0).u8(0).u8(0).varint(1).varint(codec.type_id(name).value());
    w.varint(0);
    for (int i = 0; i < depth; ++i) w.varint(0);
    return w.take();
}

CIRCUIT_TEST("components nested through block predicates are bounded on every codec path") {
    const auto& codec = *protocol::ComponentCodec::for_protocol(772);
    const protocol::ComponentContext ctx{.items = 2, .blocks = 2};
    for (auto name : {"can_place_on", "can_break"}) {
        const auto type = codec.type_id(name).value();
        const auto plain = nested(codec, name, 4);
        require(codec.canonical_value(type, plain, ctx) == plain, "ordinary nesting is retained");
        for (int depth : {2000, 200000}) {
            const auto bytes = nested(codec, name, depth);
            const auto value = codec.canonical_value(type, bytes, ctx);
            require(!value && value.error().contains("nested too deeply"), "decoded value");
            for (bool lengths : {false, true}) {
                protocol::Writer w;
                w.varint(1).varint(0).varint(type);
                if (lengths) w.varint(static_cast<std::int32_t>(bytes.size()));
                w.raw(bytes);
                protocol::Reader r(w.bytes());
                require(!codec.read(r, ctx, lengths), "decoded patch");
            }
            // A value that did not come through the decoder is refused before it is written.
            const auto patch = contracts::ComponentPatch::make(772, {{type, bytes}}, {}, {});
            require(!codec.check(patch, ctx) && !codec.to_save(type, bytes, ctx), "checked and saved value");
        }
    }
}

CIRCUIT_TEST("stacks inside components keep their own depth limit") {
    for (auto protocol : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(protocol);
        const protocol::ComponentContext ctx{.items = 2, .blocks = 2};
        const auto type = codec.type_id("container").value();
        const auto value = [&](int depth) {
            protocol::Writer w;
            for (int i = 0; i < depth; ++i) w.varint(1).varint(1).varint(1).varint(1).varint(0).varint(type);
            w.varint(0);
            return w.take();
        };
        const auto last = value(16);
        require(codec.canonical_value(type, last, ctx) == last && !codec.canonical_value(type, value(17), ctx),
                "sixteen nested containers");
    }
}

CIRCUIT_TEST("untrusted components are read within a shared allowance of nodes and tags") {
    for (auto protocol : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(protocol);
        const protocol::ComponentContext ctx{.items = 2, .blocks = 2};
        const auto patch = [&](int tags, bool broken = false) {
            protocol::Writer w;
            w.varint(1).varint(0).varint(codec.type_id("custom_data").value());
            // One root, one list and its elements of a single byte each.
            w.u8(10).u8(9).u16(1).u8('x').u8(1).i32(tags - 2);
            for (int i = 0; i < tags - 2; ++i) w.u8(0);
            if (!broken) w.u8(0);
            return w.take();
        };
        const auto read = [&](const protocol::Bytes& bytes, std::size_t* work) {
            protocol::Reader r(bytes);
            return codec.read(r, ctx, false, work).has_value();
        };
        const auto large = patch(1000);
        std::size_t work = 2100;
        require(read(large, nullptr) && read(large, &work) && work > 1000 && work < 1100 && read(large, &work) &&
                work < 100 && !read(large, &work), "values draw on one allowance");
        work = 0;
        require(!read(patch(2), &work) && read(patch(2), nullptr), "nothing is read from an empty allowance");
        work = 5000;
        require(!read(patch(1000, true), &work) && !work, "a failed value is charged in full");
    }
}

} // namespace
} // namespace circuit::test
