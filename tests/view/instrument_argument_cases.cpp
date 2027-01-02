// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/item_predicate.hpp"
#include <circuit/contracts/instrument.hpp>
#include <circuit/server/components.hpp>

namespace circuit::test {
namespace {
using contracts::ItemStack;
using namespace protocol;

CIRCUIT_TEST("instrument predicates distinguish the default horn from an explicit holder and a removal") {
    for (int version : {769, 772}) {
        const auto ctx = server::component_context(version);
        const auto& tables = *ContentTables::for_protocol(version);
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto item = [&](std::string_view text) {
            const auto parsed = server::item_argument(text, tables, codec, ctx);
            require(parsed && parsed->consumed == text.size(), text);
            return parsed->stack;
        };
        const auto accepts = [&](std::string_view text, const ItemStack& stack) {
            std::size_t consumed{};
            const auto predicate = server::parse_item_filter(text, tables, &ctx, consumed);
            require(predicate && predicate->filter && consumed == text.size(), text);
            return predicate->filter->accept(stack, {});
        };
        const auto horn = item("goat_horn"), removed = item("goat_horn[!instrument]");
        const auto ponder = item("goat_horn[instrument=ponder_goat_horn]");
        const auto sing = item("goat_horn[instrument=sing_goat_horn]");
        require(horn.components.empty() && contracts::removes_instrument(removed.components) == (version == 772) &&
                item("stone[!instrument]").components.empty(), "only the later horn owns a default");
        require(accepts("*[instrument]", horn) == (version == 772) && !accepts("*[instrument]", removed) &&
                accepts("*[!instrument]", removed) && accepts("*[instrument]", ponder), "presence and absence");
        constexpr auto exact = "*[instrument=ponder_goat_horn]";
        require(!accepts(exact, horn) && accepts(exact, ponder) && !accepts(exact, sing) &&
                accepts(exact, item("stone[instrument=ponder_goat_horn]")), "explicit holder identity");
        const auto custom = item(R"(goat_horn[instrument={sound_event:{sound_id:"x:call",range:-1f},use_duration:1,range:64,description:{text:"Bell"}}])");
        const auto fields = server::item_components(custom, tables, codec, ctx).value();
        const auto* data = fields.find("minecraft:instrument");
        require(data && data->find("description") && *data->find("description") == nbt::Tag::string("Bell") &&
                data->find("use_duration") && *data->find("use_duration") == nbt::Tag::float_(1.f), "normalized inline fields");
        for (auto text : {"goat_horn[instrument=unknown]", "goat_horn[instrument={}]",
                          "goat_horn[instrument={sound_event:missing,range:16f,use_duration:1f,description:hello}]",
                          R"(goat_horn[instrument={sound_event:"minecraft:block.bell.use",range:16f,use_duration:1f}])",
                          "goat_horn[!instrument,instrument=ponder_goat_horn]", "goat_horn[use_cooldown={seconds:0f}]",
                          R"(goat_horn[use_cooldown={seconds:1f,cooldown_group:"x:BAD"}])"})
            require(!server::item_argument(text, tables, codec, ctx), text);
    }
}

CIRCUIT_TEST("cooldown filters honor pearl, fruit and wind defaults, explicit groups and removed components") {
    for (int version : {769, 772}) {
        const auto& tables = *ContentTables::for_protocol(version);
        const auto& codec = *ComponentCodec::for_protocol(version);
        const auto item = [&](std::string_view text) {
            return server::item_argument(text, tables, codec, {}).value().stack;
        };
        const auto accepts = [&](std::string_view text, const ItemStack& stack) {
            std::size_t used{};
            auto predicate = server::parse_item_filter(text, tables, nullptr, used);
            require(predicate && predicate->filter && used == text.size(), text);
            return predicate->filter->accept(stack, {});
        };
        for (const std::string_view key : {"ender_pearl", "chorus_fruit", "wind_charge"}) {
            const auto base = item(key);
            const auto removed = item(std::string(key) + "[!use_cooldown]");
            const auto exact = key == "wind_charge" ? "[use_cooldown={seconds:0.5f}]" : "[use_cooldown={seconds:1}]";
            require(item(std::string(key) + exact) == base && accepts("*[use_cooldown]", base) &&
                    accepts(std::string("*") + exact, base), "defaults have no redundant patch");
            require(contracts::removes_use_cooldown(removed.components) && accepts("*[!use_cooldown]", removed) &&
                    !accepts(std::string("*") + exact, removed), "removed prototype is absent");
        }
        require(item("goat_horn[!use_cooldown]").components.empty() &&
                !accepts("*[use_cooldown]", item("goat_horn")), "no prototype cooldown on an instrument");
        const auto grouped = item("ender_pearl[use_cooldown={seconds:1f,cooldown_group:group}]");
        const auto effect = contracts::use_cooldown(grouped.components);
        require(effect && effect->group == "minecraft:group" && effect->seconds == 1.f &&
                accepts(R"(*[use_cooldown={seconds:1,cooldown_group:"minecraft:group"}])", grouped) &&
                !accepts("*[use_cooldown={seconds:1}]", grouped), "group participates in equality");
    }
}

} // namespace
} // namespace circuit::test
