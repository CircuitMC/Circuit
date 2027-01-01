// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/potion_label.hpp"
#include "../../src/server/splash_effects.hpp"
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit;
using namespace protocol;
using circuit::test::require;

std::string encoded(int version, std::string_view text) {
    const auto& codec = *ComponentCodec::for_protocol(version);
    const auto& tables = *ContentTables::for_protocol(version);
    const auto item = server::item_argument(text, tables, codec, {});
    require(item && item->consumed == text.size(), text);
    Writer writer;
    codec.write(writer, {}, item->stack.components);
    std::string result;
    for (auto x : writer.bytes()) {
        const auto n = std::to_integer<unsigned>(x);
        result += "0123456789abcdef"[n >> 4];
        result += "0123456789abcdef"[n & 15];
    }
    return result;
}

CIRCUIT_TEST("named splash potion arguments reproduce the two versions' slot bytes and translation keys") {
    const std::string named = R"(splash_potion[potion_contents={potion:"minecraft:swiftness",custom_name:"test",custom_effects:[{id:"minecraft:strength",duration:123}]})";
    for (int protocol : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(protocol);
        const auto& tables = *ContentTables::for_protocol(protocol);
        require(encoded(protocol, named + "]") == (protocol == 772 ? "01002a010d000104007b00010100010474657374" :
                                                                   "010029010d000104007b00010100010474657374"), "custom suffix");
        require(encoded(protocol, "splash_potion[potion_contents={} ]") == "0000", "empty contents match the default");
        const auto suffix = [&](std::string_view text) {
            const auto item = server::item_argument(text, tables, codec, {});
            require(item.has_value(), text);
            return server::potion_suffix(codec, item->stack.components);
        };
        require(suffix(named + "]") == "test" && suffix("splash_potion[potion_contents=long_swiftness]") == "swiftness" &&
                suffix("splash_potion[potion_contents={custom_name:strong_test}]") == "strong_test" &&
                suffix("splash_potion") == "empty", "only preset prefixes are stripped");
    }
    for (const auto& [value, hex] : {std::pair{"0.5f", "3f000000"}, {"2.0f", "40000000"}, {"0.0f", "00000000"}}) {
        const auto text = named + ",potion_duration_scale=" + value + "]";
        require(encoded(772, text) == std::string("02002a010d000104007b000101000104746573742b") + hex, text);
        require(!server::item_argument(text, *ContentTables::for_protocol(769), *ComponentCodec::for_protocol(769), {}),
                "this component does not exist on 769");
    }
}

CIRCUIT_TEST("splash item projections retain observed effect types, flags and field ordering") {
    for (int protocol : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(protocol);
        const auto& tables = *ContentTables::for_protocol(protocol);
        const auto item = server::item_argument(
            "splash_potion[potion_contents={potion:healing,custom_color:1122867,"
            "custom_effects:[{id:speed,duration:100,amplifier:1,show_particles:false}]}]", tables, codec, {});
        require(item.has_value(), "mixed potion");
        const auto tags = server::item_components(item->stack, tables, codec, {});
        require(tags && tags->find("minecraft:potion_contents"), "saved contents");
        const auto& potion = *tags->find("minecraft:potion_contents");
        const auto& effect = potion.find("custom_effects")->items()[0];
        const auto ordered = [](const nbt::Tag& tag) {
            std::string fields;
            for (const auto& field : tag.keys()) fields += field + " ";
            return fields;
        };
        require(ordered(potion) == (protocol == 769 ? "custom_effects potion custom_color " :
                                                      "potion custom_color custom_effects ") &&
                ordered(effect) == (protocol == 769 ? "duration amplifier show_icon id show_particles " :
                                                      "duration show_icon amplifier id show_particles "), "ordered fields");
        require(*effect.find("amplifier") == nbt::Tag::byte(1) && *effect.find("show_icon") == nbt::Tag::byte(0) &&
                *effect.find("show_particles") == nbt::Tag::byte(0), "typed flags");
        const auto impact = server::splash_effects(codec, item->stack);
        require(impact && impact->color == 1122867 && impact->instant && impact->effects.size() == 2,
                "the custom effect accompanies the instant preset");
    }
}

CIRCUIT_TEST("invalid splash names, scales and overflowing durations fail before admission") {
    for (int protocol : {769, 772}) {
        const auto& tables = *ContentTables::for_protocol(protocol);
        const auto& codec = *ComponentCodec::for_protocol(protocol);
        for (const auto* text : {"splash_potion[potion_contents={custom_name:123}]",
                                 "splash_potion[potion_duration_scale=-1.0f]",
                                 "splash_potion[potion_duration_scale=nan]",
                                 "splash_potion[potion_duration_scale=1e100f]",
                                 "splash_potion[potion_contents=swiftness,potion_duration_scale=1e30f]",
                                 "splash_potion[potion_duration_scale=0.5f,potion_duration_scale=2]",
                                 "tipped_arrow[potion_duration_scale=0.5f]",
                                 "stone[potion_duration_scale=1]",
                                 "stone[custom_data={x:1e100f}]"})
            // Only 1.21.8 has the scale, and takes every one that is not negative. 1.21.4 reads an endless number.
            require(server::item_argument(text, tables, codec, {}).has_value() ==
                    (protocol == 772 && (std::string_view(text).contains("1e30f") || std::string_view(text).starts_with("tipped") ||
                                         std::string_view(text).starts_with("stone[potion"))) ||
                    (protocol == 769 && std::string_view(text).starts_with("stone[custom_data")), text);
        const auto scalar = server::item_argument("stone[custom_data={x:0.5f}]", tables, codec, {});
        require(scalar.has_value(), "an ordinary Float is valid custom data");
        const auto fields = server::item_components(scalar->stack, tables, codec, {}).value();
        const auto* data = fields.find("minecraft:custom_data");
        require(data && data->find("x") && *data->find("x") == nbt::Tag::float_(0.5f), "fractional value retained");
    }
}
} // namespace
