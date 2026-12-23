// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/reward_tables.hpp"
#include "../support/density_pack.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/server/components.hpp>

namespace {
using namespace circuit;
using namespace circuit::gameplay;
using test::require;

GameData rewards(const contracts::VersionBundle& b) {
    test::DensityPack pack;
    const std::string path = "data/lab/loot_table/";
    pack.files[path + "extra.json"] = R"({"pools":[{"rolls":1,"entries":[
        {"type":"item","name":"apple","functions":[{"function":"set_count","count":3}]}]}]})";
    pack.files[path + "nested.json"] = R"({"type":"chest","random_sequence":"lab:choices","pools":[
        {"rolls":1,"entries":[{"type":"alternatives","children":[
          {"type":"item","name":"coal","conditions":[{"condition":"killed_by_player"}]},
          {"type":"loot_table","value":"lab:extra","functions":[{"function":"set_count","count":2,"add":true}]}]}],
          "functions":[{"function":"limit_count","limit":{"max":4}}]},
        {"rolls":1,"entries":[{"type":"sequence","children":[{"type":"item","name":"stick"},
          {"type":"empty","conditions":[{"condition":"inverted","term":{"condition":"all_of","terms":[]}}]},
          {"type":"item","name":"coal"}]}]}],
        "functions":[{"function":"set_count","count":1,"add":true}]})";
    pack.files[path + "split.json"] = R"({"pools":[{"rolls":1,"entries":[
        {"type":"item","name":"apple","functions":[{"function":"set_count","count":70},
        {"function":"set_name","name":{"text":"Orchard"}}]}]}]})";
    pack.files[path + "recursive.json"] = R"({"pools":[{"rolls":1,"entries":[
        {"type":"item","name":"stick"},{"type":"loot_table","value":"lab:recursive"}]}]})";
    pack.files[path + "unknown.json"] = R"({"pools":[{"rolls":1,"entries":[{"type":"empty"},
        {"type":"item","name":"apple","conditions":[{"condition":"inverted","term":{"condition":"lab:unknown"}}]}]}]})";
    pack.files[path + "overflow.json"] = R"({"pools":[{"rolls":1,"entries":[
        {"type":"item","name":"apple","functions":[{"function":"set_count","count":1000000}]},
        {"type":"item","name":"stick","functions":[{"function":"set_count","count":1000000}]}]}]})";
    pack.save();
    auto resources = data::DataPacks::load(b, {{}, {pack.root}}, {});
    require(resources.has_value(), resources ? "" : resources.error());
    GameData game;
    server::compile_reward_tables(game, *resources, *protocol::ContentTables::for_protocol(b.protocol),
                                  *protocol::ComponentCodec::for_protocol(b.schema.component_schema),
                                  server::component_context(b));
    return game;
}

CIRCUIT_TEST("loot programs share nested draws, apply inner modifiers first and reject incomplete alternatives") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto game = rewards(b);
        const auto& tables = game.reward_tables;
        require(!tables.contains("lab:recursive") && !tables.contains("lab:unknown"), "no partial tables");
        const auto& table = *tables.at("lab:nested");
        require(table.sequence() == "lab:choices", "explicit stream");
        RewardRandom rng{LevelRandom(71)};
        auto result = table.roll(game, rng, {});
        require(result && *result == std::vector<ItemStack>{{items::apple, 5}, {items::stick, 2}},
                "nested and incomplete sequence");
        require(rng.level.state() == LevelRandom(71).state(), "singleton choice does not consume entropy");
        result = table.roll(game, rng, {.killed_by_player = true});
        require(result && *result == std::vector<ItemStack>{{items::coal, 2}, {items::stick, 2}}, "alternate chosen");
        rng.named = RandomSequence::create(-13, table.sequence_hash(), {});
        const auto initial = rng.named;
        require(!tables.at("lab:overflow")->roll(game, rng, {}) && rng.named == initial, "rollback on output limit");
    }
}

CIRCUIT_TEST("sealed inventory splits retain generated components through every split") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        const auto game = rewards(b);
        DeferredLoot loot{DeferredLoot::Table::named, -47, "lab:split"};
        require(can_open_loot(&game, loot) && !can_open_loot(nullptr, loot), "complete table required");
        const auto contents = gameplay::detail::bonus_contents(&game, loot);
        require(contents.size() == 27 && contents == gameplay::detail::bonus_contents(&game, loot), "private stream");
        int count = 0;
        for (const auto& item : contents) {
            if (item.empty()) continue;
            require(item.item == items::apple && item.count <= 64 && item.components.protocol() == b.protocol,
                    "components on every part");
            count += item.count;
        }
        require(count == 70, "whole yield");
        for (const std::size_t size : {1, 5, 9, 27}) {
            const DeferredLoot plain{DeferredLoot::Table::named, -12534, "lab:extra"};
            auto rolled = gameplay::detail::bonus_contents(&game, plain, size);
            require(rolled.size() == size && rolled == gameplay::detail::bonus_contents(&game, plain, size),
                    "private shuffle uses the host capacity");
            int apples = 0;
            for (const auto& stack : rolled) {
                if (!stack.empty()) require(stack.item == items::apple, "single table product");
                apples += stack.count;
            }
            require(apples == 3, "contents survive even with one slot");
        }
    }
}
} // namespace
