// SPDX-License-Identifier: AGPL-3.0-only
#include "../rules/rule_stub.hpp"
#include "../support/check.hpp"
#include "../../src/gameplay/trader.hpp"
#include "../../src/server/anvil_village.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/items.hpp>
#include <fstream>
#include <set>

namespace {
using namespace circuit;
using test::require;
using protocol::nbt::Tag;

CIRCUIT_TEST("the saved wandering trader offers match the 1.21.4 catalogue including omitted defaults") {
    std::ifstream file(CIRCUIT_SOURCE_DIR "/tests/fixtures/probes/villages/offers-1.21.4.jsonl");
    std::string line;
    auth::Json catalogue;
    while (std::getline(file, line)) {
        const auto row = auth::Json::parse(line).value();
        const auto* name = row.string("case");
        if (name && *name == "wandering trader" && row.find("value")) {
            catalogue = *row.find("value");
            break;
        }
    }
    require(!catalogue.members().empty(), "recorded wandering trader");
    const auto& bundle = **contracts::BundleRegistry::select_for_replay("java-1.21.4", contracts::portal_rules);
    test::rules::RuleStub room(bundle);
    const auto item = [](const contracts::ItemStack& stack) {
        auto out = Tag::compound();
        out.set("id", Tag::string(std::string(gameplay::items::info(stack.item)->name)));
        out.set("count", Tag::int_(stack.count));
        return out;
    };
    std::set<std::string> seen;
    for (unsigned i = 1; i <= 400; ++i) {
        gameplay::Entity trader{gameplay::EntityKind::wandering_trader};
        trader.assign_spawn_id({i});
        gameplay::detail::trader::stock(room, trader);
        auto saved = Tag::compound();
        require(server::anvil::village::write_profile(saved, trader, item), "save trader offers");
        const auto* offers = saved.find("Offers");
        require(offers && offers->find("Recipes"), "trader recipe list");
        const auto& recipes = offers->find("Recipes")->items();
        require(recipes.size() == 6, "five ordinary offers and one special");
        for (const auto& recipe : recipes) {
            // The probe reads Offers.Recipes. It sees no maxUses for a four-use offer.
            const auto number = [&](const char* key) {
                const auto* field = recipe.find(key);
                return field ? std::to_string(field->integer()) : "absent";
            };
            require(recipe.find("buy") && recipe.find("sell") && recipe.find("priceMultiplier"), "priced sale");
            const auto& buy = *recipe.find("buy");
            const auto& sell = *recipe.find("sell");
            const auto key = std::format("buy {}; sell {}; uses {}, xp {}, price {}",
                buy.find("id")->text().substr(10), sell.find("id")->text().substr(10),
                number("maxUses"), number("xp"), static_cast<float>(recipe.find("priceMultiplier")->real()));
            const auto* row = catalogue.find(key);
            require(row && !recipe.find("buyB") && !recipe.find("rewardExp"), key);
            const auto matches = [&](const Tag& stack, unsigned index) {
                const auto& range = row->items().at(index).items();
                const auto count = stack.find("count")->integer();
                return count == range.at(0).as_number() && count == range.at(1).as_number();
            };
            require(matches(buy, 1) && row->items().at(2).kind() == auth::Json::Kind::null && matches(sell, 3), key);
            seen.insert(key);
        }
    }
    for (const auto& [key, _] : catalogue.members()) require(seen.contains(key), key);
}
} // namespace
