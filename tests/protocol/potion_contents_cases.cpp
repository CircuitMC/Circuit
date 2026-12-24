// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/protocol/components.hpp>

namespace circuit::test {
namespace {

CIRCUIT_TEST("potion contents keep explicit color, effect order and the optional display suffix") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("potion_contents").value();
        require(codec.potion_contents_of({}).has_value(), "a missing component is valid");
        const auto patch = [&](protocol::Bytes value) {
            return contracts::ComponentPatch::make(version, {{type, std::move(value)}}, {}, {});
        };
        auto w = protocol::Writer{};
        w.boolean(true).varint(13).boolean(true).i32(0).varint(2);
        w.varint(0).varint(2).varint(96).boolean(false).boolean(true).boolean(true).boolean(false);
        w.varint(9).varint(0).varint(81).boolean(true).boolean(false).boolean(false).boolean(false);
        w.boolean(true).string("test");
        const auto applied = patch(w.bytes());
        const auto parsed = codec.potion_contents_of(applied);
        const std::vector<protocol::ComponentCodec::ItemEffect> expected{{0, 2, 96}, {9, 0, 81, true, false, false}};
        require(parsed && parsed->potion == 13 && parsed->color == 0 && parsed->effects == expected &&
                parsed->custom_name == "test", "explicit zero color and display suffix are preserved");
        require(!codec.potion_contents_of({})->custom_name, "a missing suffix stays absent");
        require(codec.potion_effects_of(applied) == expected, "the effects-only projection stays compatible");
        for (auto value = w.bytes(); !value.empty();) {
            value.pop_back();
            require(!codec.potion_contents_of(patch(value)), "truncated potion");
        }
        const auto trailing = patch(w.u8(1).take());
        require(!codec.potion_contents_of(trailing) && codec.potion_effects_of(trailing) == expected,
                "only the strict path requires a complete suffix");
        require(!protocol::ComponentCodec::for_protocol(version == 769 ? 772 : 769)->potion_contents_of(applied),
                "a patch is tied to a single protocol");
    }
}

CIRCUIT_TEST("strict arrow potions reject invalid levels and hidden chains without changing old consumption") {
    for (auto version : {769, 772}) {
        const auto& codec = *protocol::ComponentCodec::for_protocol(version);
        const auto type = codec.type_id("potion_contents").value();
        const auto make = [&](int id, int amplifier, int duration, bool hidden) {
            protocol::Writer w;
            w.boolean(false).boolean(false).varint(1).varint(id).varint(amplifier).varint(duration);
            w.boolean(false).boolean(true).boolean(true).boolean(hidden);
            if (hidden) w.varint(0).varint(200).boolean(false).boolean(false).boolean(true).boolean(false);
            return contracts::ComponentPatch::make(version, {{type, w.boolean(false).take()}}, {}, {});
        };
        const auto nested = make(0, 1, 96, true);
        require(!codec.potion_contents_of(nested) && codec.potion_effects_of(nested) ==
                    std::vector<protocol::ComponentCodec::ItemEffect>{{0, 1, 96}}, "older path keeps only the top level");
        require(!codec.potion_contents_of(make(39, 0, 80, false)) && !codec.potion_contents_of(make(0, 256, 80, false)) &&
                    !codec.potion_contents_of(make(0, -1, 80, false)) && !codec.potion_contents_of(make(0, 0, 0, false)) &&
                    !codec.potion_contents_of(make(0, 0, -1, false)), "unknown effect, invalid level or unsupported duration");
        constexpr auto drink = protocol::ComponentCodec::PotionUse::drink;
        for (int duration : {-5, -1, 0, 1, 101}) {
            const auto contents = codec.potion_contents_of(make(0, 255, duration, false), drink);
            require(contents && contents->effects == std::vector<protocol::ComponentCodec::ItemEffect>{{0, 255, duration}},
                    "a drink preserves the signed duration");
        }
        require(!codec.potion_contents_of(nested, drink) && !codec.potion_contents_of(make(39, 0, 80, false), drink) &&
                !codec.potion_contents_of(make(0, 256, 0, false), drink), "the other drink bounds remain strict");
    }
}

} // namespace
} // namespace circuit::test
