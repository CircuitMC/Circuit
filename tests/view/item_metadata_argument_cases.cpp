// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/arrow_effects.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_metadata.hpp"
#include "../../src/server/item_predicate.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/server/components.hpp>
#include <array>

namespace circuit::test {
namespace {
using namespace protocol;
using contracts::ItemStack;
using nbt::Tag;
namespace items = gameplay::items;

struct Arguments {
    const ContentTables& tables;
    const ComponentCodec& codec;
    ComponentContext context;
    explicit Arguments(int version)
        : tables(*ContentTables::for_protocol(version)), codec(*ComponentCodec::for_protocol(version)),
          context(server::component_context(version)) {}

    ItemStack parse(std::string_view text) const {
        const auto parsed = server::item_argument(text, tables, codec, context);
        require(parsed && parsed->consumed == text.size(), text);
        return parsed->stack;
    }
    void reject(std::string_view text) const {
        require(!server::item_argument(text, tables, codec, context), text);
    }
    Tag fields(const ItemStack& stack) const {
        return server::item_components(stack, tables, codec, context).value();
    }
    bool matches(std::string_view filter, const ItemStack& stack) const {
        std::size_t used{};
        const auto value = server::parse_item_filter(filter, tables, &context, used);
        require(value && used == filter.size(), filter);
        const auto matcher = value->bind(nullptr, &context);
        require(matcher.has_value(), "exact item filter");
        return matcher->matches(stack);
    }
};

const Tag& field(const Tag& parent, std::string_view key) {
    const auto* value = parent.find(key);
    require(value != nullptr, key);
    return *value;
}

CIRCUIT_TEST("command text preserves each release's literal form, style and heterogeneous lore") {
    for (auto version : {769, 772}) {
        const bool legacy = version == 769;
        const Arguments a(version);
        const auto literal = a.fields(a.parse(R"(stone[custom_name='"Hi"'])"));
        require(field(literal, "minecraft:custom_name") == Tag::string(R"("Hi")"), "saved quotes");
        const auto raw = legacy ?
            R"(stone[custom_name='{"text":"Hi","bold":true,"color":"#aBcDeF"}',lore=['"plain"','{"text":"ok","italic":false}']])" :
            R"(stone[custom_name={text:Hi,bold:true,color:"#aBcDeF"},lore=["plain",{text:ok,italic:false}]])";
        const auto stack = a.parse(raw);
        const auto save = a.fields(stack);
        const auto& name = field(save, "minecraft:custom_name");
        const auto& lore = field(save, "minecraft:lore").items();
        require(lore.size() == 2 && a.matches(raw, stack), "typed lore in an exact filter");
        if (legacy) {
            require(name.text() == R"({"bold":true,"color":"#ABCDEF","text":"Hi"})" &&
                    lore.front().text() == R"("plain")" && lore.back().text() == R"({"italic":false,"text":"ok"})",
                    "legacy text lines are JSON");
            a.reject(R"(stone[custom_name="two words"])");
            a.reject(R"(stone[custom_name={text:Hi}])");
        } else {
            require(field(name, "color").text() == "#ABCDEF" && field(lore.front(), "").text() == "plain" &&
                    field(lore.back(), "italic") == Tag::boolean(false), "modern native text list");
            const auto array = a.fields(a.parse(R"(stone[custom_name=["one",{text:"two",bold:true}]])"));
            require(field(field(array, "minecraft:custom_name"), "text").text() == "one", "list head");
            a.reject(R"(stone[custom_name={text:X,color:invalid}])");
        }
    }
}

CIRCUIT_TEST("item command filters distinguish inherited, overridden and removed metadata") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        const auto stone = a.parse("stone[!custom_name,lore=[],item_model=stone,rarity=common,repair_cost=0]");
        require(stone.components.empty() && a.matches("stone[item_name,lore=[],item_model=stone,rarity=common]", stone) &&
                !a.matches("stone[custom_name]", stone), "implicit defaults");
        require(a.parse(version == 769 ? R"(wheat[item_name='{"translate":"item.minecraft.wheat"}'])" :
                                         R"(wheat[item_name={translate:"item.minecraft.wheat"}])").components.empty(),
                "wheat uses an item translation despite its block");
        const auto cleared = a.parse("stone[!item_name,!lore,!item_model,!rarity,!repair_cost]");
        require(cleared.components.removed().size() == 5 && a.matches("stone[!item_name,!lore,!rarity]", cleared) &&
                !a.matches("stone[lore=[]]", cleared), "explicit removals");
        const auto special = a.parse("stone[item_model=paper,tooltip_style=paper,rarity=epic,repair_cost=1.75f]");
        const auto values = a.fields(special);
        require(field(values, "minecraft:item_model").text() == "minecraft:paper" &&
                field(values, "minecraft:tooltip_style").text() == "minecraft:paper" &&
                a.matches("stone[rarity=epic,repair_cost=1]", special), "normalized ids and integer conversion");
        require(a.parse("nether_star[enchantment_glint_override=true]").components.empty() &&
                !a.parse("nether_star[enchantment_glint_override=false]").components.empty() &&
                a.parse("elytra[glider={}]").components.empty() && !a.parse("elytra[!glider]").components.empty(),
                "built-in glint and glider");
        for (auto invalid : {"stone[repair_cost=-1]", "stone[repair_cost=2147483648L]", "stone[rarity=bad]",
                             "stone[glider=true]", "stone[item_model='x:Bad']", "stone[enchantment_glint_override='true']"})
            a.reject(invalid);
    }
}

CIRCUIT_TEST("item rarity and default glint counts agree with the two observed content registries") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        std::array<int, 4> rarity{};
        int glint = 0;
        for (const auto& item : items::registry()) {
            if (!a.tables.item_id(item.name)) continue;
            const auto id = items::by_name(item.name).value();
            const auto r = server::item_metadata::default_value(id, "rarity", version);
            require(r && r->size() == 1, "one default rarity");
            ++rarity.at(std::to_integer<unsigned>(r->front()));
            glint += server::item_metadata::default_value(id, "enchantment_glint_override", version).has_value();
        }
        const auto expected = version == 769 ? std::array{1274, 77, 16, 17} : std::array{1301, 78, 17, 19};
        require(rarity == expected && glint == 7, "all item defaults except air");
        require(a.parse("goat_horn[rarity=uncommon]").components.empty() &&
                a.parse("nether_star[rarity=rare]").components.empty() &&
                a.parse("elytra[rarity=epic]").components.empty(), "named exceptions");
    }
}

CIRCUIT_TEST("command stack and durability limits use the whole patch including removals and child stacks") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        require(a.codec.type_id("max_stack_size") == 1 && a.codec.type_id("max_damage") == 2, "rule ids in both schemas");
        const auto item = a.parse("diamond_pickaxe[damage=1800,max_damage=1840]");
        require(item == a.parse("diamond_pickaxe[max_damage=1840,damage=1800]") && item.damage == 1800 &&
                items::max_damage(item) == 1840 && a.matches("diamond_pickaxe[damage=1800,max_damage=1840]", item),
                "durability is independent of argument order");
        const auto stackable = a.parse("diamond_pickaxe[!max_damage,max_stack_size=8]");
        require(items::max_stack(stackable) == 8 && !items::max_damage(stackable) &&
                a.matches("diamond_pickaxe[!max_damage,max_stack_size=8]", stackable), "stackable tools");
        require(items::max_stack(a.parse("stone[!max_stack_size]")) == 1 &&
                items::max_stack(a.parse("stone[max_stack_size=3.5f]")) == 3 &&
                a.parse("stone[max_stack_size=64]").components.empty(), "inherited and explicit limits");
        const auto nested = a.fields(a.parse("stone[container=[{slot:1,item:{id:stone,count:8,components:{max_stack_size:8}}}]]"));
        const auto& child = field(field(nested, "minecraft:container").items().at(0), "item");
        require(field(field(child, "components"), "minecraft:max_stack_size") == Tag::int_(8), "child limit retained");
        for (auto invalid : {"stone[max_stack_size=100]", "stone[max_stack_size=0]", "stone[max_damage=12]",
                             "diamond_pickaxe[max_stack_size=2]", "diamond_pickaxe[!max_damage,damage=1]",
                             "stone[max_stack_size=1,max_damage=12,damage=0]", "diamond_pickaxe[max_damage=12,damage=13]",
                             "diamond_pickaxe[max_damage=100000,damage=70000]",
                             "stone[container=[{slot:1,item:{id:stone,count:9,components:{max_stack_size:8}}}]]"})
            a.reject(invalid);
    }
}

CIRCUIT_TEST("arrow metadata preserves effects while malformed and effect-bearing removals remain invalid") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        for (std::string name : {"arrow", "spectral_arrow", "tipped_arrow"}) {
            const auto original = server::arrow_effects(a.codec, a.parse(name)).value();
            const auto changed = a.parse(name + "[custom_name=Test,rarity=rare,!item_name,!lore,!item_model,!repair_cost]");
            const auto result = server::arrow_effects(a.codec, changed);
            require(result && result->effects == original.effects && result->color == original.color &&
                    result->intangible == original.intangible, "metadata cannot change effects or recovery");
        }
        const auto bad = contracts::ComponentPatch::make(version, {{a.codec.type_id("rarity").value(), {std::byte{5}}}}, {}, {});
        require(!server::arrow_effects(a.codec, {items::arrow, 1, 0, bad}), "unknown rarity");
    }
}
} // namespace
} // namespace circuit::test
