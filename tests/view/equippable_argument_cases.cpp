// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include <circuit/contracts/equippable.hpp>

namespace circuit::test {
namespace {
using namespace protocol;

CIRCUIT_TEST("equippable command arguments reproduce the official stone stack bodies and removed helmet component") {
    for (const int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto& tables = *ContentTables::for_protocol(version);
        const auto parse = [&](std::string_view input) {
            auto arg = server::item_argument(input, tables, codec, {});
            require(arg && arg->consumed == input.size(), input);
            return arg->stack;
        };
        const auto body = [&](std::string_view text) {
            const auto stack = parse(text);
            std::string result;
            Writer w;
            codec.write(w, {}, stack.components);
            for (auto b : w.bytes()) {
                result += "0123456789abcdef"[std::to_integer<unsigned>(b) >> 4];
                result += "0123456789abcdef"[std::to_integer<unsigned>(b) & 15];
            }
            return result;
        };
        // Added and removed counts followed by the raw equippable value
        // from the two official set_slot packets, before the player uses it.
        const std::string tail = version == 772 ? "0000920a" : "";
        require(body(R"(stone[minecraft:equippable={slot:"head"}])") == "01001c0447000000010101" + tail &&
                body(R"(stone[equippable={slot:head,swappable:false}])") == "01001c0447000000010001" + tail &&
                body(R"(stone[equippable={slot:head,equip_sound:"minecraft:block.bell.use"}])") ==
                    "01001c049c01000000010101" + tail &&
                body(R"(stone[equippable={slot:head,equip_sound:{sound_id:"example:equip"}}])") ==
                    "01001c04000d6578616d706c653a657175697000000000010101" + tail &&
                body(R"(stone[equippable={slot:head,equip_sound:{sound_id:"x:wear",range:3f}}])") ==
                    "01001c040006783a776561720140400000000000010101" + tail, "defaults, flags and both sound forms");
        require(body(R"(stone[equippable={slot:head,allowed_entities:"minecraft:pig"}])") ==
                    (version == 769 ? "01001c0447000001025e010101" : "01001c0447000001025f0101010000920a") &&
                body("stone[equippable={slot:head,allowed_entities:[]}]") == "01001c044700000101010101" + tail,
                "version-specific entity registry");
        const auto removed = parse("iron_helmet[!minecraft:equippable]");
        const auto saved = server::item_components(removed, tables, codec, {});
        require(contracts::removes_equippable(removed.components) && saved && saved->find("!minecraft:equippable") &&
                body("iron_helmet[!equippable]") == "00011c", "explicit removal and hover representation");
        require(body("stone[!equippable]") == "0000", "nothing to remove");
        require(body("iron_helmet[!damage]") == "000103", "removing wear leaves the equipment component alone");
    }
}

CIRCUIT_TEST("equippable item arguments validate nested resources and keep other component parsers strict") {
    for (const int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto& tables = *ContentTables::for_protocol(version);
        for (auto malformed : {
            "stone[equippable={}]", "stone[equippable={slot:armor}]", "stone[equippable={slot:head,slot:feet}]",
            "stone[equippable={slot:head,swappable:2b}]", "stone[equippable={slot:head,equip_sound:missing}]",
            "stone[equippable={slot:head,allowed_entities:[player,missing]}]", "stone[equippable={slot:head,allowed_entities:1}]",
            "stone[equippable={slot:head,equip_sound:{sound_id:missing,range:1e100f}}]",
            R"(stone[equippable={slot:head,equip_sound:{sound_id:"UP:bad"}}])",
            "stone[equippable={slot:head},custom_data={value:1e100f}]", "stone[!equippable={}]", "iron_helmet[!damage={}]",
            "iron_helmet[!equippable,!minecraft:equippable]", "iron_helmet[equippable={slot:head},!equippable]"})
            require(!server::item_argument(malformed, tables, codec, {}), malformed);
        const auto signed_range = server::item_argument(
            R"(stone[equippable={slot:head,equip_sound:{sound_id:"x:tone",range:-1f}}])", tables, codec, {});
        require(signed_range && contracts::equippable(signed_range->stack.components).value().equip_sound.range == -1.f,
                "accepted by the two observed item commands");
        const auto scalar = server::item_argument("stone[equippable={slot:head},custom_data={value:3f}]", tables, codec, {});
        require(scalar && scalar->stack.components.added().size() == 2, "two components from the official item argument");
        const auto fields = server::item_components(scalar->stack, tables, codec, {}).value();
        const auto* data = fields.find("minecraft:custom_data");
        require(data && data->find("value") && *data->find("value") == nbt::Tag::float_(3.0f), "authored Float retained");
        const auto ordered = server::item_argument(
            R"(stone[custom_data={mark:3},minecraft:equippable={slot:"offhand",allowed_entities:"#demo:players"}] 2)",
            tables, codec, {});
        require(ordered && ordered->stack.components.added().size() == 2 &&
                contracts::equippable(ordered->stack.components).value().allowed_entities.tag == "demo:players",
                "item component order and namespaced entity tag");
    }
}

CIRCUIT_TEST("equippable arguments retain each release's complete item bytes and inventory display order") {
    // Two official /item replace set_slot bodies and /data get entity
    // Inventory responses. The old command ignores the new interaction
    // fields. Both retain asset_id and ignore the similarly named model.
    for (const int version : {769, 772}) {
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto& tables = *ContentTables::for_protocol(version);
        const bool legacy = version == 769;
        for (const bool swap : {false, true}) {
            const std::string text =
                R"(stone[minecraft:equippable={slot:"head",model:"x:model",asset_id:"x:asset",camera_overlay:"x:cam",)"
                R"(dispensable:false,swappable:)" + std::string(swap ? "true" : "false") +
                R"(,damage_on_hurt:false,equip_on_interact:true,can_be_sheared:true,shearing_sound:{sound_id:"x:snip",)"
                R"(range:4f},equip_sound:{sound_id:"x:wear",range:3f}}])";
            const auto item = server::item_argument(text, tables, codec, {}).value();
            require(item.consumed == text.size(), "whole argument");
            const auto& components = item.stack.components;
            Writer packet;
            codec.write(packet, {}, components);
            const std::string expected =
                "01001c040006783a7765617201404000000107783a61737365740105783a63616d0000" +
                std::string(swap ? "01" : "00") + "00" + (legacy ? "" : "01010006783a736e69700140800000");
            std::string actual;
            for (auto b : packet.bytes()) {
                actual += "0123456789abcdef"[std::to_integer<unsigned>(b) >> 4];
                actual += "0123456789abcdef"[std::to_integer<unsigned>(b) & 15];
            }
            require(actual == expected, "both ranges, masks and resource ids");
            const auto saved = server::item_components(item.stack, tables, codec, {}).value();
            const auto* gear = saved.find("minecraft:equippable");
            require(gear && gear->find("equip_sound") && gear->find("equip_sound")->keys() ==
                    std::vector<std::string>{"sound_id", "range"}, "sound fields");
            const std::vector<std::string> legacy_on{"camera_overlay", "dispensable", "slot", "asset_id",
                                                     "damage_on_hurt", "equip_sound"};
            const std::vector<std::string> legacy_off{"dispensable", "equip_sound", "camera_overlay",
                                                      "swappable", "slot", "asset_id", "damage_on_hurt"};
            std::vector<std::string> modern{"dispensable", "equip_on_interact", "equip_sound", "camera_overlay",
                                            "shearing_sound"};
            if (!swap) modern.push_back("swappable");
            modern.insert(modern.end(), {"asset_id", "slot", "damage_on_hurt", "can_be_sheared"});
            require(gear->keys() == (legacy ? (swap ? legacy_on : legacy_off) : modern), "inventory display order");
        }
    }
}
} // namespace
} // namespace circuit::test
