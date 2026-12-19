// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/wire.hpp"
#include "../../src/view/data_command.hpp"
#include <circuit/gameplay/world_types.hpp>

namespace circuit::test {
namespace {
using protocol::nbt::Tag;

std::string plain(const Tag& part) {
    if (part.type() == protocol::nbt::TagType::string) return part.text();
    if (const auto* literal = part.find("")) return plain(*literal);
    std::string out;
    if (const auto* text = part.find("text")) out = text->text();
    if (const auto* extra = part.find("extra"))
        for (const auto& child : extra->items()) out += plain(child);
    return out;
}

CIRCUIT_TEST("data queries display nested item lists, typed arrays and fractional values without shortening the result") {
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto& tables = *protocol::ContentTables::for_protocol(version);
        gameplay::PlayerInventory player;
        const auto query = [&](std::string_view input, std::string_view path) {
            const auto item = server::item_argument(input, tables, wire.components(), wire.component_context());
            require(item && item->consumed == input.size(), input);
            player.slots[contracts::hotbar_first] = item->stack;
            const auto result = view::player_data_query(std::span(&path, 1), player, 0, true, protocol::nbt::colored_text("Bob", "white"), tables, wire);
            require(result.find("translate") && result.find("translate")->text() == "commands.data.entity.query" &&
                    result.find("with"), path);
            return plain(result.find("with")->items().back());
        };
        const auto stack = R"(shulker_box[container=[{slot:1,item:{id:chest,components:{container:[{slot:3,item:{id:stone,count:7}}]}}}]])";
        const auto text = query(stack, "SelectedItem");
        require(text.contains(R"({item: {count: 7, id: "minecraft:stone"}, slot: 3})"), "second sparse child");
        require(query(stack, R"(SelectedItem.components."minecraft:container"[0].item.components."minecraft:container"[-1].item.count)") == "7",
                "second list index");
        const auto arrays = query("stone[use_remainder={id:stone,components:{custom_data:{s:[1,2,3],hello:3}}}]", "SelectedItem");
        require(arrays.contains(version == 769 ? "{s: [I; 1, 2, 3], hello: 3}" : "{s: [1, 2, 3], hello: 3}"),
                "observed field and array order");
        const auto floats = query("stone[equippable={slot:head},custom_data={value:3f}]", "SelectedItem");
        require(floats.contains(R"("minecraft:equippable": {slot: "head"}, "minecraft:custom_data": {value: 3.0f})"),
                "component order and original numeric type");
        if (version == 769) {
            constexpr auto record = R"(stone[lore=['"a\\"b"','"c\'d"']])";
            require(query(record, R"(SelectedItem.components."minecraft:lore")") == R"(['"a\\"b"', '"c\'d"'])",
                    "legacy JSON quoted again in SNBT");
        } else {
            constexpr auto record = R"(stone[lore=["one",{text:"two",bold:true}]])";
            require(query(record, R"(SelectedItem.components."minecraft:lore")") == R"(["one", {text: "two", bold: 1b}])" &&
                    query(record, R"(SelectedItem.components."minecraft:lore"[0])") == R"("one")",
                    "a mixed list has no empty-key wrappers in command output");
            require(query(R"(stone[custom_name="a'\"b"])", R"(SelectedItem.components."minecraft:custom_name")") ==
                    R"("a'\"b")", "the first quote selects the delimiter");
        }
        constexpr auto horn = "goat_horn[instrument=sing_goat_horn,use_cooldown={seconds:2f}]";
        for (const auto* field : {"SelectedItem", "Inventory[0]"}) {
            const auto record = query(horn, field);
            require(record.contains(R"("minecraft:instrument": "minecraft:sing_goat_horn", "minecraft:use_cooldown": {seconds: 2.0f})"),
                    "the freshly built outer map preserves the observed order on both releases");
        }
        if (version == 769) {
            const auto named = query(R"(stone[use_remainder={id:stone,components:{custom_name:'"Test"'}}])", "SelectedItem");
            require(named.contains(R"("minecraft:custom_name": '"Test"')"), "quoted legacy text component");
        }
    }
}
} // namespace
} // namespace circuit::test
