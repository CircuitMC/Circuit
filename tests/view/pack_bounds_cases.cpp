// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/recipe_book.hpp"
#include "../../src/server/server_data.hpp"
#include "live_world.hpp"
#include <set>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/loot.hpp>
#include <circuit/gameplay/random_sequence.hpp>

// Values of a data pack that no client can read or no table can mean. The
// pack loads without them.
namespace circuit::test {
namespace {
using namespace live;

struct Authored : DensityPack {
    Authored() {
        files = {{"pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"Bounds"}})"}};
    }
    void advancement(const std::string& name, const std::string& title, const std::string& icon = R"({"id":"minecraft:stone"})") {
        files["data/lab/advancement/" + name + ".json"] = R"({"display":{"icon":)" + icon + R"(,"title":)" + title +
            R"(,"description":"about"},"criteria":{"c":{"trigger":"minecraft:tick"}}})";
    }
    void table(const std::string& block, const std::string& pool) {
        files["data/minecraft/loot_table/blocks/" + block + ".json"] =
            R"({"type":"minecraft:block","pools":[{"bonus_rolls":0,)" + pool + "}]}";
    }
};

CIRCUIT_TEST("advancements with text or names that no client reads are left out and players enter") {
    for (auto version : releases) {
        Authored pack;
        const std::string longest(70'000, 'x');
        pack.advancement("plain", R"({"text":"fine","color":"red"})");
        pack.advancement("long", '"' + longest + '"');
        pack.advancement("nested", R"({"text":"a","extra":[")" + longest + R"("]})");
        pack.advancement("colour", R"({"text":"a","color":"no such colour"})");
        pack.advancement("empty", R"({"text":"a","extra":[]})");
        pack.advancement("number", R"({"translate":7})");
        pack.advancement("icon", R"("a")", R"({"id":"minecraft:stone","components":{"minecraft:custom_name":)" +
                         std::string(version == std::string_view("java-1.21.8") ? R"({"text":"a","color":"no such colour"})"
                                                                                : R"("{\"text\":\"a\",\"color\":\"no such colour\"}")") + "}}");
        pack.advancement("sherds", R"("a")", R"({"id":"minecraft:decorated_pot","components":{"minecraft:pot_decorations":["No Such Name"]}})");
        pack.save();
        Live s(version, nullptr, &pack);
        std::vector<std::string> names;
        std::string all;
        for (const auto& a : s.data->recipe_book->advancements) {
            names.push_back(a.id);
            all += " " + a.id;
        }
        require(names == std::vector<std::string>{"lab:plain"}, "only the readable one is loaded, not" + all);
        s.turn();
        require(s.here(), "the player enters");
        s.sessions->process(*s.network, *s.out, s.world->read_engine(), {}, view::Sessions::Clock::time_point{});
    }
}

CIRCUIT_TEST("recipes that name a malformed tag are left out of the book") {
    for (auto version : releases) {
        Authored pack;
        const auto recipe = [](std::string_view from) {
            return R"({"type":"minecraft:crafting_shapeless","ingredients":[")" + std::string(from) + R"("],"result":{"id":"minecraft:stick"}})";
        };
        pack.files["data/lab/recipe/good.json"] = recipe("minecraft:stone");
        pack.files["data/lab/recipe/bad.json"] = recipe("#Not A Name");
        pack.save();
        Live s(version, nullptr, &pack);
        for (const auto& r : s.data->recipe_book->recipes) require(r.id != "lab:bad", "no recipe with a name that a client refuses");
        require(s.data->recipe_book->by_id.contains("lab:good") && s.here(), "the other is shown");
    }
}

CIRCUIT_TEST("loot tables with numbers beyond any stack are refused and no table drops without end") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        Authored pack;
        const auto item = [](std::string_view functions) {
            return R"("entries":[{"type":"minecraft:item","name":"minecraft:diamond_sword","functions":[)" + std::string(functions) + "]}]";
        };
        const auto bonus = [&](std::string_view multiplier) {
            return item(R"({"function":"minecraft:apply_bonus","enchantment":"minecraft:fortune","formula":"minecraft:uniform_bonus_count",)"
                        R"("parameters":{"bonusMultiplier":)" + std::string(multiplier) + "}}");
        };
        pack.table("dirt", R"("rolls":1,)" + item(R"({"function":"minecraft:set_count","count":3})"));
        // Each is at least one conversion or loop without a meaning.
        pack.table("stone", R"("rolls":1e300,)" + item(""));
        pack.table("andesite", R"("rolls":2000000000,)" + item(""));
        pack.table("diorite", R"("rolls":1,)" + item(R"({"function":"minecraft:set_count","count":1e300})"));
        pack.table("granite", R"("rolls":1,)" + item(R"({"function":"minecraft:set_count","count":{"type":"minecraft:uniform","min":-1e300,"max":1e300}})"));
        pack.table("tuff", R"("rolls":1,)" + bonus("-5"));
        pack.table("calcite", R"("rolls":1,)" + bonus("1e300"));
        pack.table("sand", R"("rolls":1,)" + item(R"({"function":"minecraft:limit_count","limit":{"max":-1e300}})"));
        // Within the limits, and still more than a break may drop.
        pack.table("gravel", R"("rolls":1000,)" + item(R"({"function":"minecraft:set_count","count":60000})"));
        pack.save();
        const auto data = server::load_server_data(bundle, {{}, {pack.root}}).value();
        std::set<std::string> kept;
        for (const auto& [block, table] : data.game->block_loot) kept.emplace(registry::game_name(block));
        std::string names;
        for (const auto& n : kept) names += n + " ";
        require(kept == std::set<std::string>{"minecraft:dirt", "minecraft:gravel"} || kept == std::set<std::string>{"dirt", "gravel"},
                "refused tables: " + names);
        std::size_t dropped{};
        for (const auto& [block, table] : data.game->block_loot) {
            loot::BreakContext context;
            context.enchantment_level = [](std::uint32_t) { return 3L; };
            const auto items = loot::drops(table, context);
            if (items) dropped += items->size();
        }
        require(dropped == 3, "three swords and nothing from the endless one, not " + std::to_string(dropped));
    }
}
} // namespace
} // namespace circuit::test
