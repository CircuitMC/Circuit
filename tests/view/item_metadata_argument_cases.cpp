// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/arrow_effects.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_metadata.hpp"
#include "../../src/server/item_predicate.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/server/components.hpp>
#include <array>
#include <limits>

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
                             "diamond_pickaxe[max_stack_size=2]", "diamond_pickaxe[!damage,damage=1]",
                             "stone[max_stack_size=1,max_damage=12,damage=-1]", "diamond_pickaxe[max_damage=12,!damage,!damage]",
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

CIRCUIT_TEST("item commands test the raw damage rather than the effective wear and distinguish a removed component") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        const auto pristine = a.parse("flint_and_steel");
        const auto disabled = a.parse("flint_and_steel[!damage]");
        const auto inert = a.parse("flint_and_steel[!max_damage,damage=5]");
        require(a.matches("flint_and_steel[damage=0]", pristine) && a.matches("flint_and_steel[!damage]", disabled) &&
                !a.matches("flint_and_steel[damage]", disabled) && a.matches("flint_and_steel[damage=5]", inert) &&
                !inert.damage, "presence and effective wear have separate meanings");
        require(field(a.fields(disabled), "!minecraft:damage") == Tag::compound(), "save an actual removal");
        require(a.parse("stone[!damage]") == a.parse("stone") &&
                a.parse("stone[damage=0]") != a.parse("stone"), "inherited absence and explicit zero");
        auto tool = a.parse("diamond_pickaxe[max_damage=12,damage=13]");
        require(tool.damage == 12 && a.matches("diamond_pickaxe[damage=13]", tool) &&
                !a.matches("diamond_pickaxe[damage=12]", tool) &&
                field(a.fields(tool), "minecraft:damage") == Tag::int_(13), "raw value for filtering and data");
        require(items::set_damage(tool, 7) && a.matches("diamond_pickaxe[damage=7]", tool), "repair replaces raw value");
        const auto zero = a.parse("stone[max_stack_size=1,max_damage=12,damage=0]");
        require(a.matches("stone[damage=0]", zero) && field(a.fields(zero), "minecraft:damage") == Tag::int_(0),
                "explicit zero on a new durable item");
        const auto arrow = a.parse("arrow[damage=1]");
        require(server::arrow_effects(a.codec, arrow) && items::raw_damage(arrow) == 1 && !arrow.damage,
                "inert damage on an arrow");
        const auto bow = a.parse("bow[damage=385]");
        require(bow.damage == 384 && items::raw_damage(bow) == 385, "overworn bow");
        const auto child = a.parse("stone[container=[{slot:1,item:{id:diamond_sword,components:{damage:65536}}}]]");
        const auto tag = a.fields(child);
        const auto& row = field(tag, "minecraft:container").items().at(0);
        require(field(field(field(row, "item"), "components"), "minecraft:damage") == Tag::int_(65536),
                "nested commands preserve over-limit damage");
        a.reject("stone[container=[{slot:1,item:{id:diamond_sword,components:{damage:-1}}}]]");
    }
}

CIRCUIT_TEST("an item's exceptional damage survives naming and enchanting without relaxing generic patch checks") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        require(a.codec.type_id("damage") == 3, "damage id used by the rules");
        auto stack = a.parse("flint_and_steel[max_damage=20,damage=2147483647]");
        const auto original = stack;
        const auto split = items::split_damage(stack).value();
        require(!a.codec.check(stack.components, a.context) && a.codec.check(split.rest, a.context),
                "generic patches cannot smuggle in a second damage value");
        Writer writer;
        a.codec.write(writer, split.damage, split.rest);
        Reader reader(writer.bytes());
        const auto wire = a.codec.read(reader, a.context);
        require(wire && !reader.remaining() && wire->damage == INT32_MAX && wire->rest == split.rest,
                "one raw VarInt in the wire patch");
        stack.components = a.codec.with_custom_name(stack.components, "Tempered", a.context).value();
        auto context = a.context;
        context.synced = [](std::string_view) -> std::optional<std::uint32_t> { return 16; };
        const std::array<std::pair<std::uint32_t, std::int32_t>, 1> levels{{{1u, 2}}};
        stack.components = a.codec.with_enchantments(stack.components, false, levels, false, 3, context).value();
        require(items::raw_damage(stack) == INT32_MAX && stack.damage == 20 &&
                a.codec.custom_name_of(stack.components) == "Tempered", "both transforms preserve exceptional damage");
        stack.components = a.codec.with_enchantments(stack.components, false, {}, false, 0, context).value();
        stack.components = a.codec.with_custom_name(stack.components, {}, a.context).value();
        require(stack == original, "removing the changes leaves the original patch");
    }
}


CIRCUIT_TEST("farm variant item arguments preserve the three recorded registry entries") {
    const Arguments a(772);
    constexpr auto text = R"(stone[pig/variant="minecraft:cold",cow/variant="minecraft:cold",chicken/variant="minecraft:cold"])";
    const auto stack = a.parse(text);
    const auto fields = a.fields(stack);
    for (auto key : {"minecraft:pig/variant", "minecraft:cow/variant", "minecraft:chicken/variant"})
        require(field(fields, key) == Tag::string("minecraft:cold"), key);
    // Last three entries of the stone stack in components/java-1.21.8.tsv.
    Writer out;
    a.codec.write(out, {}, stack.components);
    const auto expected = Writer{}.varint(3).varint(0).u8(0x54).u8(0).u8(0x55).u8(0).u8(0x56).u8(1).u8(0).take();
    require(out.take() == expected, "the chicken registry id has a leading flag");
    a.reject(R"(stone[chicken/variant="minecraft:missing"])");
    Arguments(769).reject(text);
}

CIRCUIT_TEST("item block state keeps exact strings and resolves the light and hive defaults by release") {
    for (int version : {769, 772}) {
        const Arguments a(version);
        const auto light = a.parse("light");
        require(a.parse(R"(light[block_state={level:"3",level:"15"}])") == light &&
                a.matches(R"(light[block_state={level:"15"}])", light) &&
                a.matches("light[!block_state]", a.parse("light[!block_state]")) &&
                !a.matches("light[block_state]", a.parse("light[!block_state]")), "inherited light level");
        const auto fields = a.fields(a.parse(R"(bee_nest[block_state={honey_level:"3",waterlogged:"true"}])"));
        require(field(fields, "minecraft:block_state").keys() == std::vector<std::string>{"waterlogged", "honey_level"},
                "a legacy copy retains the fresh map's order for colliding keys");
        const auto seeds = a.parse(R"(wheat_seeds[block_state={age:"03",axis:x}])");
        require(a.matches(R"(wheat_seeds[block_state={axis:x,age:"03"}])", seeds) &&
                !a.matches(R"(wheat_seeds[block_state={age:"3",axis:x}])", seeds) &&
                !a.matches("wheat_seeds[block_state]", a.parse("wheat_seeds")) &&
                a.parse("wheat_seeds[block_state={}]") != a.parse("wheat_seeds"), "literal properties and presence");
        for (std::string name : {"bee_nest", "beehive"}) {
            const auto hive = a.parse(name);
            const auto empty = name + R"([block_state={honey_level:"0"}])";
            require(a.matches(empty, hive) == (version == 772) && (a.parse(empty) == hive) == (version == 772),
                    "only the newer hives inherit honey level zero");
            require(a.parse(name + "[bees=[]]") == hive && a.matches(name + "[bees=[]]", hive) &&
                    a.matches(name + "[!bees]", a.parse(name + "[!bees]")), "empty and removed occupants");
        }
        if (version == 772)
            require(a.matches("test_block[block_state={mode:start}]", a.parse("test_block")), "test block starts in start mode");
        for (auto bad : {"wheat_seeds[block_state={age:3}]", "lever[block_state={powered:true}]",
                         "light[block_state=[]]", "light[block_state={},!block_state]"})
            a.reject(bad);
    }
}

CIRCUIT_TEST("hive item arguments preserve ordered bee tags and normalize only the declared timers") {
    for (int version : {769, 772}) {
        const Arguments a(version);
        const auto hive = a.parse(R"(bee_nest[bees=[{ticks_in_hive:-3.9d,min_ticks_in_hive:2b,entity_data:"{id:bee}",extra:1},)"
                                  R"({ticks_in_hive:2147483648L,min_ticks_in_hive:1e10f,entity_data:{}}]])");
        require(a.matches("bee_nest[bees=[{ticks_in_hive:-3,min_ticks_in_hive:2,entity_data:{id:bee}},"
                          "{ticks_in_hive:-2147483648,min_ticks_in_hive:2147483647}]]", hive) &&
                !a.matches("bee_nest[bees=[]]", hive), "ordered records with signed Int timers");
        const auto fields = a.fields(hive);
        const auto& values = field(fields, "minecraft:bees").items();
        require(values.size() == 2 && values[0].keys().size() == 3 && values[1].keys().size() == 2 &&
                field(field(values[0], "entity_data"), "id") == Tag::string("bee") &&
                field(values[1], "ticks_in_hive") == Tag::int_(INT32_MIN), "save defaults and omit empty data");
        const auto child = a.parse(R"(stone[bundle_contents=[{id:beehive,components:{block_state:{honey_level:"3"},)"
                                   R"(bees:[{ticks_in_hive:1,min_ticks_in_hive:2,entity_data:{Flags:[B;1b,2b]}}]}}]])");
        const auto outer = a.fields(child);
        const auto& patch = field(field(outer, "minecraft:bundle_contents").items().at(0), "components");
        require(field(field(patch, "minecraft:block_state"), "honey_level") == Tag::string("3") &&
                field(field(field(patch, "minecraft:bees").items().at(0), "entity_data"), "Flags") == Tag::byte_array({1, 2}),
                "nested occupants with typed arrays");
        for (auto bad : {"beehive[bees={}]", "beehive[bees=[{}]]", "beehive[bees=[{ticks_in_hive:0}]]",
                         "beehive[bees=[{ticks_in_hive:0,min_ticks_in_hive:3,entity_data:1}]]",
                         "beehive[bees=[{ticks_in_hive:[],min_ticks_in_hive:3}]]"})
            a.reject(bad);
    }
}

CIRCUIT_TEST("entity component commands preserve typed fields and distinguish a bucket's inherited empty tag") {
    for (int version : {769, 772}) {
        const Arguments a(version);
        const auto displayed = a.fields(a.parse("cow_spawn_egg[entity_data={id:cow,Age:-100,Silent:1b}]"));
        require(field(displayed, "minecraft:entity_data").keys() == std::vector<std::string>{"Silent", "id", "Age"},
                "an outer entity tag uses the full field table in both versions");
        const auto egg = a.parse("cow_spawn_egg[entity_data={id:cow,Age:-100}]");
        require(a.parse(R"(cow_spawn_egg[entity_data='{Age:-100,id:cow}'])") == egg &&
                a.matches("cow_spawn_egg[entity_data={Age:-100,id:cow}]", egg) &&
                !a.matches("cow_spawn_egg[entity_data={id:cow}]", egg) &&
                !a.matches(R"(cow_spawn_egg[entity_data={id:"minecraft:cow",Age:-100}])", egg),
                "the complete tag, including the id spelling, participates in an exact filter");
        const auto custom = a.parse(R"(cow_spawn_egg[entity_data={id:pig,id:"x:unknown",Health:5f,Age:-60s}])");
        const auto fields = a.fields(custom);
        const auto& tag = field(fields, "minecraft:entity_data");
        require(field(tag, "id") == Tag::string("x:unknown") && field(tag, "Health") == Tag::float_(5) &&
                field(tag, "Age") == Tag::short_(-60), "last duplicate and precise numeric fields");
        const auto block = a.parse(R"(barrel[block_entity_data={id:"",Items:[{Slot:2b,id:"minecraft:stone",count:3}]}])");
        require(a.matches("barrel[block_entity_data]", block), "a stored id need not identify a supported block");
        require(a.parse("stone[!block_entity_data,!entity_data,!bucket_entity_data]") == a.parse("stone"),
                "removing absent defaults is a no-op");
        for (std::string name : {"axolotl", "cod", "pufferfish", "salmon", "tadpole", "tropical_fish"}) {
            name += "_bucket";
            const auto original = a.parse(name);
            const auto cleared = a.parse(name + "[!bucket_entity_data]");
            require(a.parse(name + "[bucket_entity_data={}]") == original &&
                    a.matches(name + "[bucket_entity_data={}]", original) &&
                    !a.matches(name + "[bucket_entity_data]", cleared) &&
                    a.matches(name + "[!bucket_entity_data]", cleared) &&
                    field(a.fields(cleared), "!minecraft:bucket_entity_data") == Tag::compound(),
                    "six animal buckets inherit a present empty compound");
        }
        require(!a.matches("water_bucket[bucket_entity_data]", a.parse("water_bucket")) &&
                a.matches("cod_bucket[bucket_entity_data={id:1}]", a.parse("cod_bucket[bucket_entity_data={id:1}]")),
                "a bucket tag does not require a string id");
        for (auto bad : {"stone[entity_data={}]", "cow_spawn_egg[entity_data={Age:-100}]",
                         "stone[block_entity_data={id:1}]", "stone[entity_data=1]", "cod_bucket[bucket_entity_data=[]]",
                         "cod_bucket[bucket_entity_data='bad snbt']", "cow_spawn_egg[entity_data={id:pig},!entity_data]"})
            a.reject(bad);
    }
}

CIRCUIT_TEST("nested entity component commands honor release-specific numeric and mixed lists") {
    for (int version : {769, 772}) {
        const Arguments a(version);
        const auto box = a.parse("stone[container=[{slot:1,item:{id:cow_spawn_egg,components:{entity_data:"
                                 "{id:cow,Pos:[1d,2d,3d],Hits:[3,4],Tags:[a,b]}}}}]]");
        const auto saved = a.fields(box);
        const auto& row = field(saved, "minecraft:container").items().at(0);
        const auto& actor = field(field(field(row, "item"), "components"), "minecraft:entity_data");
        require(field(actor, "Hits").type() == (version == 769 ? nbt::TagType::int_array : nbt::TagType::list) &&
                field(actor, "Pos").items().size() == 3, "nested component types");
        constexpr auto mixed = R"(stone[entity_data={id:cow,mixed:[1,"two"]}])";
        if (version == 769) a.reject(mixed);
        else {
            const auto value = a.parse(mixed);
            const auto fields = a.fields(value);
            const auto& list = field(field(fields, "minecraft:entity_data"), "mixed").items();
            require(field(list.at(0), "") == Tag::int_(1) && field(list.at(1), "") == Tag::string("two") &&
                    a.matches(mixed, value), "canonical heterogeneous list representation");
        }
    }
}

CIRCUIT_TEST("food and consumable command defaults, removals and exact filters are independent") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        const auto apple = a.parse("apple[food={nutrition:4,saturation:2.4f},consumable={}]");
        require(apple.components.empty() && a.matches("apple[food,consumable={}]", apple) &&
                a.matches("apple[food={nutrition:4,saturation:2.4}]", apple), "plain apple");
        const auto milk = a.parse("milk_bucket");
        require(a.matches("milk_bucket[!food,consumable,use_remainder]", milk) &&
                !a.matches("milk_bucket[consumable={}]", milk), "implicit milk action");
        const auto empty = a.parse("milk_bucket[!food,!consumable,!use_remainder]");
        require(empty.components.removed().size() == 2 && a.matches("milk_bucket[!consumable,!use_remainder]", empty) &&
                !a.matches("milk_bucket[consumable]", empty), "remove active default");
        require(a.parse("stone[!food,!consumable]").components.empty(), "absent components");
        const auto plain = a.parse("rotten_flesh[consumable={}]");
        require(plain.components.added().size() == 1 && a.matches("rotten_flesh[consumable={}]", plain) &&
                !a.matches("rotten_flesh[consumable={}]", a.parse("rotten_flesh")), "override hunger effect");
        const auto nested = a.parse("stone[use_remainder={id:milk_bucket,components:{'!minecraft:consumable':{}}}]");
        const auto save = a.fields(nested);
        require(field(field(field(save, "minecraft:use_remainder"), "components"), "!minecraft:consumable") ==
                Tag::compound(), "nested removal");
    }
}

CIRCUIT_TEST("food commands apply numeric conversions and preserve inline consumption sounds") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        const auto text = "stone[food={nutrition:5,nutrition:0,saturation:6,can_always_eat:true},"
                          "consumable={consume_seconds:0.01,animation:drink,sound:{sound_id:'x:sip',range:4},"
                          "has_consume_particles:false},use_remainder={id:bowl}]";
        const auto stack = a.parse(text);
        require(a.matches(text, stack), "same exact filter");
        const auto save = a.fields(stack);
        const auto& food = field(save, "minecraft:food");
        const auto& use = field(save, "minecraft:consumable");
        require(field(food, "nutrition") == Tag::int_(0) && field(food, "saturation") == Tag::float_(6) &&
                field(food, "can_always_eat") == Tag::boolean(true), "zero food with saturation");
        require(field(use, "consume_seconds") == Tag::float_(0.01f) &&
                field(field(use, "sound"), "range") == Tag::float_(4) &&
                field(use, "has_consume_particles") == Tag::boolean(false), "consumption properties");
        const auto zero = a.parse("stone[food={nutrition:2,saturation:-0f}]");
        require(zero == a.parse("stone[food={nutrition:2,saturation:0f}]"), "command Float zero");
        const auto type = a.codec.type_id("food").value();
        const auto raw = Writer{}.varint(2).f32(-0.f).boolean(false).take();
        const auto disk = contracts::ComponentPatch::make(version, {{type, raw}}, {}, {});
        const auto original = field(a.fields({items::stone, 1, 0, disk}), "minecraft:food");
        require(a.codec.from_save(type, original, a.context) == raw, "inspection preserves existing negative zero");
        const auto overflow = a.parse("stone[food={nutrition:2,saturation:1e100d}]");
        require(field(field(a.fields(overflow), "minecraft:food"), "saturation") ==
                Tag::float_(std::numeric_limits<float>::infinity()) && a.matches("stone[food]", overflow),
                "a saturated Float survives inspection");
        a.reject("stone[consumable={consume_seconds:1e100d}]");
        const auto wide = a.fields(a.parse("stone[food={nutrition:4294967297L,saturation:-3f}]"));
        require(field(field(wide, "minecraft:food"), "nutrition") == Tag::int_(1), "low 32 bits");
        for (auto bad : {"stone[food={nutrition:-1,saturation:1}]", "stone[food={nutrition:1}]",
                         "stone[consumable={consume_seconds:-1}]", "stone[consumable={sound:{}}]",
                         "stone[consumable={on_consume_effects:[{type:unknown}]}]"}) a.reject(bad);
    }
}

CIRCUIT_TEST("command consumables retain action grouping and the built-in effects of each food") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        for (auto preset : {
                 "rotten_flesh[consumable={on_consume_effects:[{type:apply_effects,effects:[{id:hunger,duration:600}],probability:0.8f}]}]",
                 "golden_apple[consumable={on_consume_effects:[{type:apply_effects,effects:[{id:regeneration,duration:100,"
                 "amplifier:1},{id:absorption,duration:2400}]}]}]",
                 "milk_bucket[consumable={animation:drink,sound:'minecraft:entity.generic.drink',has_consume_particles:false,"
                 "on_consume_effects:[{type:clear_all_effects}]}]",
                 "honey_bottle[consumable={animation:drink,consume_seconds:2,sound:'minecraft:item.honey_bottle.drink',"
                 "has_consume_particles:false,on_consume_effects:[{type:remove_effects,effects:poison}]}]",
                 "chorus_fruit[consumable={on_consume_effects:[{type:teleport_randomly,diameter:16f}]}]",
                 "ominous_bottle[consumable={animation:drink,sound:'minecraft:entity.generic.drink',has_consume_particles:false,"
                 "on_consume_effects:[{type:play_sound,sound:'minecraft:item.ominous_bottle.dispose'}]}]"}) {
            const auto stack = a.parse(preset);
            require(stack.components.empty() && a.matches(preset, stack), preset);
        }
        const auto split = "golden_apple[consumable={on_consume_effects:[{type:apply_effects,effects:[{id:regeneration,"
                           "duration:100,amplifier:1}]},{type:apply_effects,effects:[{id:absorption,duration:2400}]}]}]";
        require(!a.parse(split).components.empty() && !a.matches(split, a.parse("golden_apple")), "two action groups");
        for (auto bad : {"stone[consumable={on_consume_effects:[{type:apply_effects}]}]",
                         "stone[consumable={on_consume_effects:[{type:remove_effects,effects:unknown}]}]",
                         "stone[consumable={on_consume_effects:[{type:teleport_randomly,diameter:0}]}]",
                         "stone[consumable={on_consume_effects:[{type:apply_effects,effects:[],probability:1.1f}]}]"})
            a.reject(bad);
    }
}

CIRCUIT_TEST("item predicates compare the top effect while stored consumables retain their hidden levels") {
    for (auto version : {769, 772}) {
        const Arguments a(version);
        const auto text = "stone[consumable={on_consume_effects:[{type:apply_effects,effects:[{id:speed,amplifier:1,"
                          "duration:15,hidden_effect:{id:poison,duration:90,show_particles:false}}]}]}]";
        const auto stack = a.parse(text);
        const auto fields = a.fields(stack);
        const auto& actions = field(field(fields, "minecraft:consumable"), "on_consume_effects").items();
        const auto& lower = field(field(actions.at(0), "effects").items().at(0), "hidden_effect");
        require(!lower.find("id") && field(lower, "duration") == Tag::int_(90) &&
                field(lower, "show_icon") == Tag::boolean(false), "a hidden level has details only");
        require(a.matches("stone[consumable={on_consume_effects:[{type:apply_effects,effects:[{id:speed,amplifier:1,"
                          "duration:15}]}]}]", stack), "the visible level determines the filter");
        require(!a.matches("stone[consumable={on_consume_effects:[{type:apply_effects,effects:[{id:speed,amplifier:1,"
                           "duration:16}]}]}]", stack), "a changed duration does not match");
    }
}

} // namespace
} // namespace circuit::test
