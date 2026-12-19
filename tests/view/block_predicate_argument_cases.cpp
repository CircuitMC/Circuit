// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/block_predicate_components.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/adventure.hpp>
#include <circuit/server/components.hpp>

namespace circuit::test {
namespace {
using namespace protocol;
using nbt::Tag;
namespace adventure = gameplay::adventure;
namespace blocks = gameplay::blocks;

const Tag& field(const Tag& tag, std::string_view key) {
    const auto* value = tag.find(key);
    require(value != nullptr, key);
    return *value;
}

CIRCUIT_TEST("item block predicates preserve property bounds and the two adventure command forms") {
    for (auto version : {769, 772}) {
        const bool legacy = version == 769;
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(
            legacy ? "java-1.21.4" : "java-1.21.8", contracts::portal_rules);
        const auto& tables = *ContentTables::for_protocol(version);
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto context = server::component_context(version);
        const auto parse = [&](std::string_view text) {
            const auto result = server::item_argument(text, tables, codec, context);
            require(result && result->consumed == text.size(), text);
            return result->stack;
        };
        const auto fields = [&](const contracts::ItemStack& stack) {
            return server::item_components(stack, tables, codec, context).value();
        };
        const auto stack = parse(legacy ?
            R"(stone[can_place_on={predicates:[{blocks:composter,state:{level:{min:"3",max:"5"}}},{blocks:stone}],show_in_tooltip:false}])" :
            R"(stone[can_place_on=[{blocks:composter,state:{level:{min:"3",max:"5"}}},{blocks:stone}]])");
        for (int level = 0; level <= 8; ++level) {
            const auto target = blocks::composter(static_cast<std::uint8_t>(level));
            require(adventure::can_place_on(bundle, stack, target) == (3 <= level && level <= 5), "inclusive level range");
        }
        require(adventure::can_place_on(bundle, stack, blocks::stone()), "second alternative");
        const auto values = fields(stack);
        const auto& saved = field(values, "minecraft:can_place_on");
        if (legacy) require(field(saved, "show_in_tooltip") == Tag::boolean(false), "769 tooltip");
        const auto& list = legacy ? field(saved, "predicates") : saved;
        require(list.items().size() == 2 && field(list.items().at(1), "blocks").text() == "minecraft:stone",
                "ordered alternatives");
        const auto pick = parse(R"(diamond_pickaxe[can_break={blocks:composter,state:{level:{max:"4"}}}])");
        require(adventure::can_break(bundle, pick, blocks::composter(4)) &&
                !adventure::can_break(bundle, pick, blocks::composter(5)), "one-sided property range");
        require(parse("stone[!can_place_on,!can_break]").components.empty(), "no default to remove");
        require(!adventure::can_place_on(bundle, parse("stone[can_place_on={blocks:[]}]"), blocks::stone()) &&
                adventure::can_place_on(bundle, parse("stone[can_place_on={}]"), blocks::stone()), "empty set versus wildcard");
        for (auto invalid : {"stone[can_place_on=[]]", "stone[can_place_on={blocks:missing}]",
                             "stone[can_place_on={state:{level:4}}]", "stone[can_place_on={state:{level:{max:6}}}]",
                             "stone[can_place_on={nbt:7}]", "stone[can_place_on={blocks:[stone,stone],nbt:'{x'}]"})
            require(!server::item_argument(invalid, tables, codec, context), invalid);
        const auto wrong = legacy ? "stone[can_place_on=[{}]]" : "stone[can_place_on={predicates:[{}]}]";
        require(!server::item_argument(wrong, tables, codec, context), "the other release's wrapper");
        const auto part = stack.components.added().front();
        for (std::size_t n = 0; n < part.value.size(); ++n)
            require(!server::block_predicate_to_tag(codec, part.type, std::span{part.value}.first(n), context),
                    "truncated block predicate");
    }
}

CIRCUIT_TEST("command block predicates retain nested NBT types and exact and partial component matchers") {
    for (auto version : {769, 772}) {
        const auto& tables = *ContentTables::for_protocol(version);
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto context = server::component_context(version);
        const auto parse = [&](std::string_view text) { return server::item_argument(text, tables, codec, context); };
        const auto item = parse("bundle[bundle_contents=[{id:stone,components:{can_break:{blocks:barrel,nbt:{x:1,l:[1,2,3],a:[I;7,8]}}}}]]");
        require(item.has_value(), "nested predicate");
        const auto fields = server::item_components(item->stack, tables, codec, context).value();
        const auto& nested = field(fields, "minecraft:bundle_contents").items().at(0);
        const auto& block = field(field(nested, "components"), "minecraft:can_break");
        const auto& value = version == 769 ? field(block, "predicates").items().at(0) : block;
        require(field(value, "nbt").text() == (version == 769 ? "{a:[I;7,8],l:[I;1,2,3],x:1}" : "{a:[I;7,8],l:[1,2,3],x:1}"),
                "legacy arrays and modern lists");
        if (version == 769) continue;
        const auto both = parse("stone[can_place_on={blocks:stone,components:{damage:2},predicates:{custom_data:{a:1b}}}]");
        require(both.has_value(), "two different matcher registries");
        const auto result = server::item_components(both->stack, tables, codec, context).value();
        const auto& clause = field(result, "minecraft:can_place_on");
        require(field(field(clause, "components"), "minecraft:damage") == Tag::int_(2) &&
                field(field(clause, "predicates"), "minecraft:custom_data") == Tag::string("{a:1b}"),
                "exact damage and partial SNBT");
        for (auto bad : {"stone[can_break={components:{damage:-1}}]", "stone[can_break={components:{unknown:4}}]",
                         "stone[can_break={predicates:{damage:{durability:{min:invalid}}}}]",
                         "stone[can_break={predicates:{custom_data:2}}]"})
            require(!parse(bad), bad);
    }
}

CIRCUIT_TEST("block tags in item commands and clear filters bind to the selected pack on every use") {
    for (auto version : {769, 772}) {
        const auto* jar = official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(
            version == 769 ? "java-1.21.4" : "java-1.21.8", contracts::portal_rules);
        const auto& tables = *ContentTables::for_protocol(version);
        const auto& codec = *ComponentCodec::for_protocol(version);
        auto data = server::load_server_data(bundle, {jar, {}}).value();
        const auto& ctx = data.components;
        const auto parse = [&](std::string_view text) { return server::item_argument(text, tables, codec, ctx); };
        require(!parse(R"(stone[can_place_on={blocks:"#x:missing"}])") &&
                !parse(R"(stone[can_place_on={blocks:["#logs"]}])"), "missing tag or a tag inside a direct list");
        for (std::string_view text : {R"(stone[can_place_on={blocks:"#mineable/pickaxe"}])",
                                      R"(bundle[bundle_contents=[{id:stone,components:{can_break:{blocks:"#logs"}}}]])"}) {
            const auto item = parse(text);
            require(item && item->consumed == text.size(), text);
            if (text.starts_with("stone")) {
                require(adventure::can_place_on(bundle, item->stack, blocks::stone(), data.game.get()) &&
                        !adventure::can_place_on(bundle, item->stack, blocks::stone()), "resolved tag required");
            }
            std::size_t consumed{};
            const auto filter = server::parse_item_filter(text, tables, &ctx, consumed);
            require(filter && consumed == text.size(), "parse exact predicate");
            const auto bound = filter->bind(&*data.packs, &ctx);
            require(bound && bound->matches(item->stack), "matching stack after initial binding");
            auto changed = ctx;
            changed.has_block_tag = [](std::string_view) { return false; };
            require(!filter->bind(&*data.packs, &changed), "tag disappeared on reload");
        }
    }
}

} // namespace
} // namespace circuit::test
