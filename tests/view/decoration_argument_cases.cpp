// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include <circuit/server/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
using contracts::ItemStack;

struct Decoration {
    const ContentTables& tables;
    const ComponentCodec& codec;
    ComponentContext context;

    explicit Decoration(int version)
        : tables(*ContentTables::for_protocol(version)), codec(*ComponentCodec::for_protocol(version)),
          context(server::component_context(version)) {}

    ItemStack parse(std::string_view text) const {
        const auto item = server::item_argument(text, tables, codec, context);
        require(item && item->consumed == text.size(), text);
        return item->stack;
    }
    server::ItemPredicate predicate(std::string_view text) const {
        std::size_t consumed{};
        const auto p = server::parse_item_filter(text, tables, &context, consumed);
        require(p && p->filter && consumed == text.size(), text);
        return *p;
    }
    Tag fields(const ItemStack& stack) const {
        return server::item_components(stack, tables, codec, context).value();
    }
};

CIRCUIT_TEST("armor decoration commands retain legacy visibility and normalize modern colors and trims") {
    for (int version : {769, 772}) {
        const Decoration arg(version);
        const auto base = arg.parse("leather_helmet[dyed_color=1122867]");
        require(arg.codec.dyed_color_of(base.components) == 1122867, "integer color");
        const auto colored = arg.fields(base);
        const auto& dye = *colored.find("minecraft:dyed_color");
        if (version == 769) {
            require(*dye.find("rgb") == Tag::int_(1122867) && !dye.find("show_in_tooltip"), "compound shorthand");
            const auto hidden = arg.parse("leather_helmet[dyed_color={rgb:1122867,show_in_tooltip:false}]");
            require(hidden != base && arg.fields(hidden).find("minecraft:dyed_color")->find("show_in_tooltip")->integer() == 0,
                    "legacy dye tooltip");
            require(!server::item_argument("leather_helmet[dyed_color=[0.25f,0.5f,0.75f]]", arg.tables, arg.codec, arg.context),
                    "no RGB array in 769");
        } else {
            require(dye == Tag::int_(1122867), "modern integer");
            const auto rgb = arg.parse("leather_helmet[dyed_color=[0.25f,0.5f,0.75f]]");
            require(arg.codec.dyed_color_of(rgb.components) == -12615745, "observed alpha and channel conversion");
            require(!server::item_argument("leather_helmet[dyed_color={rgb:1122867}]", arg.tables, arg.codec, arg.context),
                    "no legacy compound in 772");
        }
        const auto armor = arg.parse("diamond_chestplate[trim={material:gold,pattern:coast,show_in_tooltip:false}]");
        const auto projected = arg.fields(armor);
        const auto& trim = *projected.find("minecraft:trim");
        require(*trim.find("material") == Tag::string("minecraft:gold") && *trim.find("pattern") == Tag::string("minecraft:coast") &&
                (version == 769 ? trim.find("show_in_tooltip") && !trim.find("show_in_tooltip")->integer() :
                                  !trim.find("show_in_tooltip")), "tooltip exists only on 769");
        const auto expected = Writer{}.varint(5).varint(2).take();
        auto raw = expected;
        if (version == 769) raw.push_back(std::byte{0});
        require(armor.components.added().front().value == raw, "gold and coast holder ids from the slot fixture");
        for (auto bad : {"stone[base_color=missing]", "stone[trim={material:gold}]", "stone[trim={material:gold,pattern:missing}]",
                         "stone[banner_patterns=[{pattern:stripe_top,color:unknown}]]", "stone[dyed_color=[0.1f,0.5f]]"})
            require(!server::item_argument(bad, arg.tables, arg.codec, arg.context), bad);
    }
}

CIRCUIT_TEST("banners and shields distinguish a default empty layer list from a removed component") {
    for (int version : {769, 772}) {
        const Decoration arg(version);
        const auto empty = arg.parse("red_banner[banner_patterns=[]]");
        const auto shield = arg.parse("shield[banner_patterns=[]]");
        const auto explicit_list = arg.parse("stone[banner_patterns=[]]");
        const auto removed = arg.parse("shield[!banner_patterns]");
        require(empty.components.empty() && shield.components.empty() && !explicit_list.components.empty() &&
                removed.components.removed().size() == 1, "list ownership follows the item");
        const auto predicate = arg.predicate("*[banner_patterns=[]]").bind(nullptr, &arg.context).value();
        require(predicate.matches(empty) && predicate.matches(shield) && predicate.matches(explicit_list) &&
                !predicate.matches(removed), "empty presence and removal");
        const auto result = arg.parse("shield[base_color=orange,banner_patterns=[{pattern:stripe_top,color:red}]]");
        const auto tag = arg.fields(result);
        const auto& layer = tag.find("minecraft:banner_patterns")->items().at(0);
        require(*tag.find("minecraft:base_color") == Tag::string("orange") &&
                *layer.find("pattern") == Tag::string("minecraft:stripe_top") &&
                *layer.find("color") == Tag::string("red") && arg.codec.banner_layers(result.components) == 1, "shield layer");
        require(result.components.added().front().value == Writer{}.varint(1).varint(39).varint(14).take(),
                "official top stripe holder and red dye");
    }
}

CIRCUIT_TEST("compiled trim and banner filters refuse registry changes after reload") {
    for (int version : {769, 772}) {
        const Decoration arg(version);
        for (const auto& [filter, registry] : std::vector<std::pair<std::string, std::string_view>>{
                 {"[trim={material:gold,pattern:coast}]", "trim_material"},
                 {"[trim={material:gold,pattern:coast}]", "trim_pattern"},
                 {"[banner_patterns=[{pattern:stripe_top,color:red}]]", "banner_pattern"}}) {
            const auto item = arg.parse("stone" + filter);
            const auto predicate = arg.predicate("*" + filter);
            require(predicate.bind(nullptr, &arg.context).value().matches(item), "current context");
            auto moved = arg.context;
            moved.id_of = [registry, id = arg.context.id_of](std::string_view name, std::string_view key) {
                auto result = id(name, key);
                if (name == registry && result) ++*result;
                return result;
            };
            require(!predicate.bind(nullptr, &moved) && !predicate.bind(nullptr, nullptr), "no stale numeric holder ids");
        }
    }
}

} // namespace
} // namespace circuit::test
