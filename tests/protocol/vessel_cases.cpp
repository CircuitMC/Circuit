// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {

CIRCUIT_TEST("cauldron washing removes one banner layer and validates the entire pattern list") {
    for (const auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("banner_patterns").value();
        const auto other = codec.type_id("custom_name").value();
        protocol::ComponentContext ctx;
        ctx.synced = [](std::string_view registry) -> std::optional<std::uint32_t> {
            if (registry == "banner_pattern") return 40;
            return {};
        };
        const auto patch = [&](protocol::Bytes value) {
            return contracts::ComponentPatch::make(version, {{type, std::move(value)}}, {other}, {});
        };
        const auto inline_layer = [](protocol::Writer& w) -> protocol::Writer& {
            return w.varint(0).string("example:crest").string("banner.crest").varint(12);
        };
        auto w = protocol::Writer{};
        inline_layer(w.varint(3).varint(1).varint(0)).varint(39).varint(15);
        const auto original = patch(w.bytes());
        const auto two = codec.washed_banner(original, ctx);
        auto layers = protocol::Writer{};
        require(two == patch(inline_layer(layers.varint(2).varint(1).varint(0)).take()), "keep the inline layer");
        const auto one = codec.washed_banner(*two, ctx);
        require(one == patch(protocol::Writer{}.varint(1).varint(1).varint(0).take()), "remove the inline layer");
        const auto plain = codec.washed_banner(*one, ctx);
        require(plain == contracts::ComponentPatch::make(version, {}, {other}, {}), "restore the default and keep unrelated removals");
        require(!codec.washed_banner(*plain, ctx) && !codec.washed_banner({}, ctx), "a plain banner cannot be washed");
        for (auto bytes = w.bytes(); !bytes.empty();) {
            bytes.pop_back();
            require(!codec.washed_banner(patch(bytes), ctx), "truncated layer");
        }
        require(!codec.washed_banner(patch(w.u8(1).take()), ctx), "trailing data");
        require(!codec.washed_banner(patch(protocol::Writer{}.varint(0).take()), ctx), "no layers");
        require(!codec.washed_banner(patch(protocol::Writer{}.varint(1).varint(41).varint(2).take()), ctx), "unknown holder");
        require(!codec.washed_banner(patch(protocol::Writer{}.varint(1).varint(1).varint(16).take()), ctx), "invalid dye");
        require(!codec.washed_banner(original, {}), "missing registry");
        const auto& peer = *protocol::ComponentCodec::for_protocol(version == 769 ? 772 : 769);
        require(!peer.washed_banner(original, ctx), "foreign pattern schema");
    }
}

} // namespace
} // namespace circuit::test
