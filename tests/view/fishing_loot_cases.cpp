// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/gameplay/fishing_loot.hpp"
#include "../../src/server/server_data.hpp"
#include "../support/check.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <set>

namespace {
using namespace circuit;
using namespace circuit::contracts;
using namespace circuit::gameplay;
using circuit::test::require;

CIRCUIT_TEST("fishing loot uses the loaded tables and the separate random loot enchantment tag") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = test::official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" :
                                                                       "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        auto setup = server::load_server_data(bundle, {jar, {}}).value();
        const auto& data = *setup.game;
        const auto& f = data.fishing;
        require(f.lure && f.luck && f.lure != f.luck && f.pools.size() == 3, "rod registry and category table");
        require(f.pools.at(0).items.size() == 13 && f.pools.at(1).items.size() == 6 &&
                f.pools.at(2).items.size() == 4 && f.pools.at(1).open_water, "resolved subtables");
        require(!data.table_enchantments.empty() && !f.enchantments.empty(), "both enchantment tags");
        for (const auto& choice : data.table_enchantments)
            require(std::ranges::find(f.enchantments, choice.id, &GameData::TableEnchantment::id) != f.enchantments.end(),
                    "ordinary enchantments are still offered");
        const auto more = std::ranges::any_of(f.enchantments, [&](const auto& e) {
            return std::ranges::find(data.table_enchantments, e.id, &GameData::TableEnchantment::id) ==
                   data.table_enchantments.end();
        });
        require(more, "loot can include treasure enchantments");
        LevelRandom first(3), again(3);
        std::set<std::uint16_t> treasures;
        for (int i = 0; i < 100; ++i) {
            auto item = gameplay::detail::fishing_loot(data, first, 100, true, "minecraft:plains");
            require(item && item == gameplay::detail::fishing_loot(data, again, 100, true, "minecraft:plains"),
                    "same draws produce the same result");
            treasures.insert(item->item);
            const bool book = item->item == items::enchanted_book;
            if (book || item->item == items::bow || item->item == items::fishing_rod) {
                require(!data.enchantments_of(item->components, book).empty(), "stored or equipped enchantments");
                if (!book) require(item->damage * 4 >= items::max_damage(*item) * 3, "treasure wear");
            }
        }
        require(treasures == std::set<std::uint16_t>{items::name_tag, items::saddle, items::bow,
                items::fishing_rod, items::enchanted_book, items::nautilus_shell}, "all six treasure results");
        require(!gameplay::detail::fishing_loot(data, first, 100, false, "minecraft:plains"), "no eligible entry");
        bool water = false, ink = false, bamboo = false;
        for (int i = 0; i < 1000; ++i) {
            auto item = gameplay::detail::fishing_loot(data, first, -100, false, "minecraft:plains").value();
            require(item.item != items::bamboo, "jungle predicate");
            water |= item.item == items::potion && data.water_bottle(item.components);
            ink |= item.item == items::ink_sac && item.count == 10;
            bamboo |= gameplay::detail::fishing_loot(data, again, -100, false, "minecraft:bamboo_jungle").value().item == items::bamboo;
        }
        require(water && ink && bamboo, "water bottle, ink and jungle junk");
    }
}
} // namespace
