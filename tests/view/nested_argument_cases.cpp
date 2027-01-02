// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/nested_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include <circuit/server/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;
using contracts::ItemStack;

struct Nested {
    const ContentTables& tables;
    const ComponentCodec& codec;
    ComponentContext context;
    explicit Nested(int version)
        : tables(*ContentTables::for_protocol(version)), codec(*ComponentCodec::for_protocol(version)),
          context(server::component_context(version)) {}

    ItemStack parse(std::string_view text) const {
        const auto result = server::item_argument(text, tables, codec, context);
        require(result && result->consumed == text.size(), text);
        return result->stack;
    }
    Tag fields(const ItemStack& stack) const {
        return server::item_components(stack, tables, codec, context).value();
    }
    server::ItemPredicate predicate(std::string_view text) const {
        std::size_t consumed{};
        const auto result = server::parse_item_filter(text, tables, &context, consumed);
        require(result && result->filter && consumed == text.size(), text);
        return *result;
    }
};

const Tag& field(const Tag& parent, std::string_view key) {
    const auto* result = parent.find(key);
    require(result != nullptr, key);
    return *result;
}

CIRCUIT_TEST("equipment stack arguments use exact counts, active prototypes and a shared nested budget") {
    for (int version : {769, 772}) {
        const Nested arg(version);
        server::nested_argument::Components input{arg.tables, arg.codec, arg.context};
        const auto item = [](std::string id) {
            auto tag = Tag::compound();
            tag.set("id", Tag::string(std::move(id)));
            return tag;
        };
        const auto stone = arg.parse("stone");
        require(input.stack(item("stone")) == stone, "absent count is one");
        for (const auto& count : {Tag::byte(2), Tag::short_(2), Tag::int_(2), Tag::long_(2)}) {
            auto tag = item("minecraft:stone");
            tag.set("count", count);
            auto pair = stone;
            pair.count = 2;
            require(input.stack(tag) == pair, "integer counts at each width");
        }
        auto armor = item("iron_chestplate");
        auto fields = Tag::compound();
        fields.set("damage", Tag::int_(7));
        auto protection = Tag::compound();
        protection.set("types", Tag::string("#is_fire"));
        fields.set("damage_resistant", std::move(protection));
        armor.set("components", fields);
        require(input.stack(armor) == arg.parse("iron_chestplate[damage=7,damage_resistant={types:'#is_fire'}]"),
                "durability and versioned component patch");
        auto helmet = item("netherite_helmet");
        fields = Tag::compound();
        fields.set("!minecraft:damage_resistant", Tag::compound());
        helmet.set("components", fields);
        require(input.stack(helmet) == arg.parse("netherite_helmet[!damage_resistant]"), "native protection removal");
        const auto before = input.budget;
        for (const auto& count : {Tag::byte(0), Tag::short_(-1), Tag::int_(100), Tag::long_(1LL << 35),
                                  Tag::float_(1), Tag::double_(1.5), Tag::string("1")}) {
            auto bad = item("stone");
            bad.set("count", count);
            require(!input.stack(bad), "invalid count cannot default to one");
        }
        auto bad = item("stone");
        bad.set("Count", Tag::byte(1));
        armor.set("count", Tag::int_(2));
        require(!input.stack(bad) && !input.stack(armor) && !input.stack(Tag::compound()) && !input.stack(Tag::string("stone")) &&
                !input.stack(item("air")) && !input.stack(item("missing:test")), "strict keys, stack limits and registry");
        bad = item("stone");
        bad.set("components", Tag::int_(0));
        require(!input.stack(bad) && input.budget.bytes == before.bytes && input.budget.slots == before.slots,
                "rejections preserve the budget");
        auto bag = item("bundle");
        auto entries = Tag::list(TagType::compound);
        entries.push(item("stone"));
        entries.push(item("stick"));
        fields = Tag::compound();
        fields.set("bundle_contents", std::move(entries));
        bag.set("components", std::move(fields));
        input.budget.slots = 2;
        require(!input.stack(bag) && input.budget.slots == 2, "outer item plus two children exceed two slots");
        input.budget.slots = 3;
        require(input.stack(bag) == arg.parse("bundle[bundle_contents=[{id:stone},{id:stick}]]") &&
                input.budget.slots == 0 && !input.stack(item("stone")), "nested slots are charged exactly once");
        input.budget = {.bytes = 1};
        require(!input.stack(item("stone")) && input.budget.bytes == 1, "byte budget includes the root stack");
        const auto& other = *ComponentCodec::for_protocol(version == 769 ? 772 : 769);
        server::nested_argument::Components foreign{arg.tables, other, arg.context};
        require(!foreign.stack(item("stone")), "mismatched item table");
    }
}

CIRCUIT_TEST("nested item arguments validate every indexed occurrence and retain the last stack for each slot") {
    for (int version : {769, 772}) {
        const Nested arg(version);
        const auto stack = arg.parse("blue_shulker_box[container=[{slot:255,item:{id:stone,count:64}},{slot:1b,item:{id:stone}},"
                                     "{slot:1s,item:{id:diamond_pickaxe,count:0,components:{damage:42}}}]]");
        const auto same = arg.parse("blue_shulker_box[container=[{slot:1,item:{id:diamond_pickaxe,components:{damage:42}}},"
                                    "{slot:255,item:{id:stone,count:64}}]]");
        require(same == stack, "slot order and overridden values are not part of the patch");
        const auto fields = arg.fields(stack);
        const auto& slots = field(fields, "minecraft:container").items();
        require(slots.size() == 2 && field(slots.at(0), "slot") == Tag::int_(1) &&
                field(slots.at(1), "slot") == Tag::int_(255), "sparse Int slots");
        const auto& pick = field(slots.at(0), "item");
        require(field(pick, "id") == Tag::string("minecraft:diamond_pickaxe") && field(pick, "count") == Tag::int_(1) &&
                field(field(pick, "components"), "minecraft:damage") == Tag::int_(42), "count and durability");
        const auto custom = arg.parse("barrel[container=[{slot:0,item:{id:stone,count:65,components:{max_stack_size:70}}}]]");
        const auto data = arg.fields(custom);
        const auto& first = field(field(data, "minecraft:container").items().at(0), "item");
        require(field(first, "count") == Tag::int_(65) &&
                field(field(first, "components"), "minecraft:max_stack_size") == Tag::int_(70), "patched item limit");
        for (auto invalid : {
                "stone[container=[{slot:-1,item:{id:stone}}]]", "stone[container=[{slot:256,item:{id:stone}}]]",
                "stone[container=[{slot:0,item:{id:air}},{slot:0,item:{id:dirt}}]]",
                "stone[container=[{slot:1,item:{id:stone,count:65}}]]",
                "stone[container=[{slot:1,item:{id:stone,count:6,components:{max_stack_size:5}}}]]",
                "stone[container=[{slot:1,item:{id:diamond_sword,components:{max_damage:70000,damage:65536}}}]]",
                "stone[container=[{slot:1,item:{id:stone,components:{custom_data:1}}}]]",
                "stone[container=[{slot:1,item:{id:stone,components:{unknown:1}}}]]",
                "stone[container=[{slot:1,item:{id:stone,components:{container:[],\"!container\":{}}}}]]",
                "stone[use_remainder={id:air}]", "stone[use_remainder=[]]", "bundle[bundle_contents=[{}]]"})
            require(!server::item_argument(invalid, arg.tables, arg.codec, arg.context), invalid);
    }
}

CIRCUIT_TEST("nested command lists and remainders preserve child effects, authored counts and removed defaults") {
    for (int version : {769, 772}) {
        const Nested arg(version);
        const auto stack = arg.parse("stone[bundle_contents=[{id:stone,count:65},{id:shulker_box,components:{container:["
            "{slot:3,item:{id:suspicious_stew,components:{suspicious_stew_effects:[{id:night_vision,duration:100}]}}}]}}],"
            "charged_projectiles=[{id:arrow},{id:tipped_arrow,components:{potion_contents:{potion:swiftness}}}],"
            "use_remainder={id:chest,components:{\"!container\":{}}}]");
        const auto fields = arg.fields(stack);
        const auto& contents = field(fields, "minecraft:bundle_contents").items();
        const auto& inside = field(field(contents.at(1), "components"), "minecraft:container").items().at(0);
        const auto& stew = field(field(field(inside, "item"), "components"), "minecraft:suspicious_stew_effects").items().at(0);
        require(contents.size() == 2 && field(contents.front(), "count") == Tag::int_(65) &&
                field(stew, "id") == Tag::string("minecraft:night_vision") &&
                field(stew, "duration") == Tag::int_(100), "bundle order and nested stew");
        const auto& shots = field(fields, "minecraft:charged_projectiles").items();
        require(shots.size() == 2 && field(field(field(shots.at(1), "components"), "minecraft:potion_contents"), "potion") ==
                Tag::string("minecraft:swiftness"), "tipped projectile");
        const auto& parts = field(field(fields, "minecraft:use_remainder"), "components");
        require(field(parts, "!minecraft:container") == Tag::compound(), "explicit child removal");
        require(arg.parse("stone[use_remainder={id:stone,count:100}]") == arg.parse("stone[use_remainder={id:stone}]"),
                "out-of-range command count uses the observed default");
        require(arg.parse("stone[use_remainder={id:stone,count:99}]") != arg.parse("stone[use_remainder={id:stone}]"),
                "valid nonstandard count survives");
    }
}

CIRCUIT_TEST("nested argument filters compare defaults, removals and registry holders after reload") {
    for (int version : {769, 772}) {
        const Nested arg(version);
        for (const auto& [name, field] : std::vector<std::pair<std::string, std::string>>{
                {"shulker_box", "container=[]"}, {"barrel", "container=[]"}, {"campfire", "container=[]"},
                {"red_bundle", "bundle_contents=[]"}, {"crossbow", "charged_projectiles=[]"},
                {"honey_bottle", "use_remainder={id:glass_bottle}"}, {"potion", "use_remainder={id:glass_bottle}"},
                {"milk_bucket", "use_remainder={id:bucket}"}, {"suspicious_stew", "use_remainder={id:bowl}"}}) {
            const auto key = field.substr(0, field.find('='));
            const auto normal = arg.parse(name + "[" + field + "]");
            const auto removed = arg.parse(name + "[!" + key + "]");
            const auto explicit_value = arg.parse("stone[" + field + "]");
            const auto absent = arg.parse("stone[!" + key + "]");
            require(normal.components.empty() && !explicit_value.components.empty() &&
                    removed.components.removed().size() == 1 && absent.components.empty(), "versioned defaults");
            const auto present = arg.predicate("*[" + key + "]").bind(nullptr, &arg.context).value();
            const auto exact = arg.predicate("*[" + field + "]").bind(nullptr, &arg.context).value();
            const auto negative = arg.predicate("*[!" + key + "]").bind(nullptr, &arg.context).value();
            for (const auto& stack : {normal, explicit_value})
                require(present.matches(stack) && exact.matches(stack) && !negative.matches(stack), field);
            for (const auto& stack : {removed, absent})
                require(!present.matches(stack) && !exact.matches(stack) && negative.matches(stack), key);
        }
        const std::string trimmed = "[container=[{slot:4,item:{id:diamond_chestplate,components:{"
                                    "trim:{material:gold,pattern:coast}}}}]]";
        const auto exact = arg.predicate("*" + trimmed);
        const auto box = arg.parse("chest" + trimmed);
        require(exact.bind(nullptr, &arg.context).value().matches(box), "known names and active registry");
        auto moved = arg.context;
        moved.id_of = [lookup = arg.context.id_of](std::string_view registry, std::string_view name) {
            auto id = lookup(registry, name);
            if (registry == "trim_pattern" && id) ++*id;
            return id;
        };
        require(!exact.bind(nullptr, &moved) && !exact.bind(nullptr, nullptr), "a nested registry changed");
    }
}

CIRCUIT_TEST("nested instrument predicates bind their registry and preserve removed and grouped cooldowns") {
    for (int version : {769, 772}) {
        const Nested arg(version);
        const std::string fields =
            R"([bundle_contents=[{id:goat_horn,components:{instrument:sing_goat_horn,use_cooldown:{seconds:1,cooldown_group:group}}},)"
            R"({id:ender_pearl,components:{"!use_cooldown":{}}},{id:wind_charge,components:{use_cooldown:{seconds:0.5f}}}]])";
        const auto stack = arg.parse("bundle" + fields);
        const auto components = arg.fields(stack);
        const auto& list = field(components, "minecraft:bundle_contents").items();
        const auto& horn = field(list.at(0), "components");
        require(field(horn, "minecraft:instrument") == Tag::string("minecraft:sing_goat_horn") &&
                field(field(horn, "minecraft:use_cooldown"), "cooldown_group") == Tag::string("minecraft:group") &&
                field(field(list.at(1), "components"), "!minecraft:use_cooldown") == Tag::compound() &&
                !list.at(2).find("components"), "canonical nested additions and removal");
        const auto predicate = arg.predicate("*" + fields);
        require(predicate.bind(nullptr, &arg.context).value().matches(stack), "exact stack match");
        auto changed = arg.context;
        changed.id_of = [](std::string_view, std::string_view) { return std::optional<std::uint32_t>{0}; };
        require(!predicate.bind(nullptr, &changed) && !predicate.bind(nullptr, nullptr),
                "never silently rebind the same instrument name to a different registry id");
    }
}

CIRCUIT_TEST("custom data arguments retain finite scalars and distinguish legacy numeric arrays from modern lists") {
    for (int version : {769, 772}) {
        const Nested arg(version);
        const std::string input = "{a:[1,2],b:[1b,2b],c:[1L,2L],d:[1s,2s],e:[1f,2f],"
                                  "g:[B;1b,2b],h:[I;1,2],i:[L;1L,2L],j:0.5f,k:1.25d}";
        const auto top = arg.fields(arg.parse("stone[custom_data=" + input + "]"));
        const auto nested = arg.fields(arg.parse("stone[use_remainder={id:stone,components:{custom_data:" + input + "}}]"));
        const auto& data = field(top, "minecraft:custom_data");
        const auto& child = field(field(field(nested, "minecraft:use_remainder"), "components"), "minecraft:custom_data");
        require(nbt::canonical(data) == nbt::canonical(child), "same types in a child stack");
        require(field(data, "a").type() == (version == 769 ? TagType::int_array : TagType::list) &&
                field(data, "b").type() == (version == 769 ? TagType::byte_array : TagType::list) &&
                field(data, "c").type() == (version == 769 ? TagType::long_array : TagType::list) &&
                field(data, "d").element() == TagType::short_ && field(data, "e").element() == TagType::float_,
                "wire and save tag kinds");
        require(field(data, "g").type() == TagType::byte_array && field(data, "h").type() == TagType::int_array &&
                field(data, "i").type() == TagType::long_array && field(data, "j") == Tag::float_(0.5f) &&
                field(data, "k") == Tag::double_(1.25), "explicit arrays and fractional scalars");
        const auto stack = arg.parse("stone[custom_data={s:[1,2]}]");
        const auto exact = arg.predicate("*[custom_data={s:[I;1,2]}]").bind(nullptr, &arg.context).value();
        require(exact.matches(stack) == (version == 769), "exact filters distinguish list and array kinds");
        // A list holds all that the filter lists; a numeric array must be equal.
        const auto partial = [&](std::string_view text) { return arg.predicate(text).bind(nullptr, &arg.context).value().matches(stack); };
        require(partial("*[custom_data~{s:[2]}]") == (version == 772) && !partial("*[custom_data~{s:[3]}]") &&
                partial("*[custom_data~{s:[I;1,2]}]") == (version == 769), "partial matching of lists and arrays");
        // Recorded with data modify: 1.21.8 takes any whole numbers in an array and
        // no infinite number, 1.21.4 is the other way round.
        for (auto text : {"stone[custom_data={s:[I;1b]}]", "stone[custom_data={s:[L;2]}]", "stone[custom_data={s:-NaNf}]",
                          "stone[custom_data={s:+Infinityf}]", "stone[custom_data={s:1e999d}]"}) {
            const bool array = std::string_view(text).contains(';');
            require(server::item_argument(text, arg.tables, arg.codec, arg.context).has_value() == (array == (version == 772)), text);
        }
    }
}

CIRCUIT_TEST("preloaded crossbows preserve charge order and normalize only supported child fields") {
    for (int version : {769, 772}) {
        Nested arg(version);
        const std::string body = "[charged_projectiles=[{id:arrow,count:99},{id:stone,count:100},"
            "{id:tipped_arrow,components:{potion_contents:{potion:harming},intangible_projectile:{x:1}}},"
            "{id:firework_rocket},{id:wooden_sword,count:2,components:{damage:11}}]]";
        const auto stack = arg.parse("crossbow" + body);
        const auto fields = arg.fields(stack);
        const auto& shots = field(fields, "minecraft:charged_projectiles").items();
        require(shots.size() == 5 && field(shots[0], "count") == Tag::int_(99) &&
                field(shots[1], "count") == Tag::int_(1) && field(shots[4], "count") == Tag::int_(2),
                "unbounded by the item limit, invalid command counts default to one");
        const auto& arrow = field(shots[2], "components");
        require(field(arrow, "minecraft:intangible_projectile") == Tag::compound() &&
                field(field(arrow, "minecraft:potion_contents"), "potion") == Tag::string("minecraft:harming"),
                "unit and instant potion coexist");
        const auto exact = arg.predicate("*" + body).bind(nullptr, &arg.context).value();
        require(exact.matches(stack) && !exact.matches(arg.parse("crossbow")), "charged predicate uses the entire list");
        const auto plain = arg.parse("crossbow[charged_projectiles=[{id:arrow}]]");
        require(arg.parse(R"(crossbow[charged_projectiles=[{id:arrow,components:{"!intangible_projectile":{}}}]])") == plain,
                "removing a nondefault marker is a no-op");
        for (auto bad : {"crossbow[charged_projectiles=[{}]]", "crossbow[charged_projectiles=[{id:air}]]",
                         "crossbow[charged_projectiles=[{id:arrow,components:{intangible_projectile:0b}}]]"})
            require(!server::item_argument(bad, arg.tables, arg.codec, arg.context), bad);
        std::string many = "[{id:arrow}";
        for (unsigned i = 1; i < 257; ++i) many += ",{id:arrow}";
        many += "]]";
        const auto all = arg.fields(arg.parse("crossbow[charged_projectiles=" + many));
        require(field(all, "minecraft:charged_projectiles").items().size() == 257 &&
                !server::item_argument("bundle[bundle_contents=" + many, arg.tables, arg.codec, arg.context),
                "only charges can exceed 256 entries");
    }
}
} // namespace
} // namespace circuit::test
