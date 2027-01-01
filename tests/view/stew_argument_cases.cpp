// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/consumption.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include "../../src/server/stew_components.hpp"
#include <circuit/gameplay/items.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;
using contracts::ItemStack;

ItemStack stew_item(int version, const std::string& text) {
    const auto& codec = *ComponentCodec::for_protocol(version);
    const auto& tables = *ContentTables::for_protocol(version);
    auto item = server::item_argument(text, tables, codec, {});
    require(item && item->consumed == text.size(), text);
    return item->stack;
}

CIRCUIT_TEST("suspicious stew arguments retain observed wire bytes and the ordered effects used at consumption") {
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto& tables = *ContentTables::for_protocol(version);
        const auto night = stew_item(version,
            R"(suspicious_stew[suspicious_stew_effects=[{id:"minecraft:night_vision",duration:100}]])");
        Writer wire;
        wire.varint(night.count).varint(tables.item_id("minecraft:suspicious_stew").value());
        codec.write(wire, {}, night.components);
        const auto expected = Writer{}.varint(1).varint(version == 769 ? 1244 : 1275).varint(1).varint(0)
            .varint(version == 769 ? 42 : 44).varint(1).varint(15).varint(100).take();
        require(wire.bytes() == expected, "official night vision stack");
        const auto mix = stew_item(version, "suspicious_stew[suspicious_stew_effects=["
            "{id:poison,duration:100},{id:speed,duration:120},{id:speed,duration:20,amplifier:3},{id:haste}]]");
        const auto effects = server::consumed_effects(codec, mix);
        require(effects.size() == 4 && effects[0].first == 18 && effects[0].second.duration == 100 &&
                effects[1].first == 0 && effects[1].second.duration == 120 && effects[2].first == 0 &&
                effects[2].second.duration == 20 && effects[2].second.amplifier == 0 &&
                effects[3].first == 2 && effects[3].second.duration == 160, "ordered, duplicate, implicit and default effects");
        const auto tag = server::item_components(mix, tables, codec, {}).value();
        const auto& saved = tag.find("minecraft:suspicious_stew_effects")->items();
        require(saved.size() == 4 && !saved[2].find("amplifier") && !saved[3].find("duration") &&
                *saved[3].find("id") == Tag::string("minecraft:haste"), "default omitted with qualified id");
        require(stew_item(version, "suspicious_stew[suspicious_stew_effects=[{id:weakness,duration:8s}]]") ==
                stew_item(version, "suspicious_stew[suspicious_stew_effects=[{id:weakness,duration:8}]]"), "short command literal");
    }
}

CIRCUIT_TEST("stew item filters distinguish an empty default, an explicit empty list, a removal and ordered values") {
    for (int version : {769, 772}) {
        const auto& tables = *ContentTables::for_protocol(version);
        const auto accepts = [&](const std::string& text, const ItemStack& stack) {
            std::size_t consumed{};
            const auto predicate = server::parse_item_filter(text, tables, nullptr, consumed);
            require(predicate && predicate->filter && consumed == text.size(), text);
            return predicate->filter->accept(stack, {});
        };
        const auto empty = stew_item(version, "suspicious_stew[suspicious_stew_effects=[]]");
        const auto stone = stew_item(version, "stone[suspicious_stew_effects=[]]");
        const auto removed = stew_item(version, "suspicious_stew[!suspicious_stew_effects]");
        require(empty.components.empty() && !stone.components.empty() && removed.components.removed().size() == 1, "default ownership");
        require(accepts("*[suspicious_stew_effects]", empty) && accepts("*[suspicious_stew_effects=[]]", empty) &&
                accepts("*[suspicious_stew_effects=[]]", stone) && !accepts("*[suspicious_stew_effects]", removed) &&
                accepts("*[!suspicious_stew_effects]", removed), "presence and exact empty filter");
        const auto value = stew_item(version, "suspicious_stew[suspicious_stew_effects=[{id:night_vision},{id:speed}]]");
        require(accepts("*[suspicious_stew_effects=[{id:night_vision,duration:160},{id:speed}]]", value) &&
                !accepts("*[suspicious_stew_effects=[{id:speed},{id:night_vision}]]", value), "the order matters");
    }
}

CIRCUIT_TEST("saved stew effects reject lossy conversions and retain signed durations") {
    using server::StewForm;
    for (int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto& tables = *ContentTables::for_protocol(version);
        for (auto bad : {"[{id:missing}]", "[{}]", "[{id:speed,duration:1.5}]", "[{id:speed,duration:2147483648L}]",
                         "[{id:speed,unknown:1}]", "{}", "[1]"})
            require(!server::item_argument(std::string("suspicious_stew[suspicious_stew_effects=") + bad + "]", tables, codec, {}),
                    "invalid effect list");
        for (int duration : {-2, -1, 0, 1, 160, 2147483647}) {
            const auto stack = stew_item(version, "suspicious_stew[suspicious_stew_effects=[{id:haste,duration:" +
                std::to_string(duration) + "}]]");
            const auto& part = stack.components.added().front();
            const auto value = server::stew_to_tag(codec, stack.components, part).value();
            require(codec.stew_effects_of(stack.components).at(0).duration == duration &&
                    server::stew_from_tag(value, StewForm::saved) == part.value, "duration round trip");
        }
        auto list = Tag::list(TagType::compound), one = Tag::compound();
        one.set("id", Tag::string("minecraft:haste"));
        one.set("amplifier", Tag::int_(1));
        list.push(one);
        require(!server::stew_from_tag(list, StewForm::saved), "the extra saved field would be lost");
        auto bad = Tag::list(TagType::compound), flag = Tag::compound();
        flag.set("id", Tag::string("minecraft:haste"));
        flag.set("duration", Tag::short_(8));
        bad.push(flag);
        require(!server::stew_from_tag(bad, StewForm::saved), "wrong duration width");
        const auto id = codec.type_id("suspicious_stew_effects").value();
        const auto malformed = contracts::ComponentPatch::make(version, {{id, Bytes{std::byte{0}, std::byte{1}}}}, {}, {});
        require(!server::stew_to_tag(codec, malformed, malformed.added().front()), "trailing effect bytes");
    }
}

} // namespace
} // namespace circuit::test
