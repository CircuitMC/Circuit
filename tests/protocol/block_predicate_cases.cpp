// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {

CIRCUIT_TEST("block component predicates include the network NBT following each partial matcher id") {
    const auto& codec = *protocol::ComponentCodec::for_protocol(772);
    const protocol::ComponentContext ctx{.blocks = 2};
    for (auto name : {"can_place_on", "can_break"}) {
        const auto type = codec.type_id(name).value();
        // 1.21.8 stone with a damage predicate or a custom data matcher.
        for (std::string_view capture : {"0101020100000001000a03000664616d6167650000000200",
                                         "0101020100000001040800067b613a31627d"}) {
            protocol::Bytes bytes;
            for (std::size_t i = 0; i < capture.size(); i += 2)
                bytes.push_back(static_cast<std::byte>(std::stoi(std::string(capture.substr(i, 2)), nullptr, 16)));
            require(codec.canonical_value(type, bytes, ctx) == bytes, "partial matcher value");
            for (std::size_t i = 0; i < bytes.size(); ++i)
                require(!codec.canonical_value(type, std::span{bytes}.first(i), ctx), "truncated partial matcher");
            for (bool lengths : {false, true}) {
                protocol::Writer w;
                w.varint(1).varint(0).varint(type);
                if (lengths) w.varint(static_cast<std::int32_t>(bytes.size()));
                w.raw(bytes).u8(42);
                protocol::Reader r(w.bytes());
                const auto patch = codec.read(r, ctx, lengths);
                require(patch && r.remaining() == 1 && r.u8() == 42 && codec.check(patch->rest, ctx) == patch->rest,
                        "partial matcher ends at the next field");
            }
            bytes[8] = std::byte{127};
            require(!codec.canonical_value(type, bytes, ctx), "unknown matcher without registry data");
        }
    }
}

} // namespace
} // namespace circuit::test
