// SPDX-License-Identifier: AGPL-3.0-only
// What a loot table reads from the entity a roll is about, and what an
// enchantment adds to the experience of a killed mob
// (phase3-20261223/packs/loot_conditions, enchantment_effects).
#include "avatar_fixture.hpp"
#include <filesystem>
#include <fstream>

namespace circuit::test::avatar {
namespace {

struct Pack {
    std::filesystem::path root;
    Pack() {
        auto path = (std::filesystem::temp_directory_path() / "circuit-rewards-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary pack");
        root = path;
        std::ofstream(root / "pack.mcmeta") << R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"x"}})";
    }
    Pack(const Pack&) = delete;
    Pack& operator=(const Pack&) = delete;
    ~Pack() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    void file(const std::string& path, std::string_view text) const {
        std::filesystem::create_directories((root / "data" / path).parent_path());
        std::ofstream(root / "data" / path) << text;
    }
    [[nodiscard]] std::shared_ptr<server::ServerData> load(const contracts::VersionBundle& bundle) const {
        const auto jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) return {};
        return std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {root}}).value());
    }
};

std::string table(std::string_view condition) {
    return R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:diamond"}],"conditions":[)" +
           std::string(condition) + "]}]}";
}

CIRCUIT_TEST("a loot table reads the scores of the player it is for") {
    const Pack pack;
    const auto scores = [](std::string_view range) {
        return table(R"({"condition":"minecraft:entity_scores","entity":"this","scores":)" + std::string(range) + "}");
    };
    pack.file("probe/loot_table/high.json", scores(R"({"points":{"min":5}})"));
    pack.file("probe/loot_table/none.json", scores("{}"));
    pack.file("probe/loot_table/other.json", scores(R"({"missing":{"min":0}})"));
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto data = pack.load(bundle);
        if (!data) continue;
        Host h(version, portal_rules, nullptr, 0, true, data, false, 2, true);
        h.join();
        for (int i = 0; i < 3; ++i) h.tick();
        const auto diamonds = [&] {
            int n = 0;
            for (const auto& stack : h.engine->player(player)->slots)
                if (!stack.empty() && stack.item == gameplay::items::by_name("minecraft:diamond")) n += stack.count;
            return n;
        };
        const auto run = [&](std::string_view command) {
            h.command(command);
            h.tick();
            h.tick();
        };
        run("loot give @s loot probe:none");
        require(diamonds() == 1, "no score asked");
        run("loot give @s loot probe:high");
        run("loot give @s loot probe:other");
        require(diamonds() == 1, "an objective that does not exist");
        run("scoreboard objectives add points dummy");
        run("loot give @s loot probe:high");
        require(diamonds() == 1, "a player without a score");
        run("scoreboard players set @s points 4");
        run("loot give @s loot probe:high");
        require(diamonds() == 1, "a score below the range");
        run("scoreboard players set @s points 5");
        run("loot give @s loot probe:high");
        run("loot give @s loot probe:other");
        require(diamonds() == 2, "a score in the range");
    }
}

CIRCUIT_TEST("enchantments change the experience of a killed mob in the order they list") {
    const Pack pack;
    pack.file("minecraft/enchantment/looting.json", R"({"anvil_cost":4,"description":{"translate":"enchantment.minecraft.looting"},
        "max_cost":{"base":65,"per_level_above_first":9},"max_level":3,"min_cost":{"base":15,"per_level_above_first":9},
        "slots":["mainhand"],"supported_items":"#minecraft:enchantable/sword","weight":2,"effects":{"minecraft:mob_experience":[
            {"effect":{"type":"minecraft:add","value":{"type":"minecraft:linear","base":10,"per_level_above_first":10}}},
            {"effect":{"type":"minecraft:multiply","factor":2},"requirements":{"condition":"minecraft:entity_properties",
                "entity":"this","predicate":{"type":"minecraft:zombie"}}}]}})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto data = pack.load(bundle);
        if (!data) continue;
        const auto found = data->game->enchantment_effects.find(data->game->looting.value());
        require(found != data->game->enchantment_effects.end(), "an enchantment with this effect alone is kept");
        const auto& effects = found->second;
        const auto experience = [&](std::string_view victim, std::int32_t level) {
            return gameplay::enchantments::mob_experience(effects, 5.f, {victim, level});
        };
        require(experience("minecraft:pig", 1) == 15.f && experience("minecraft:pig", 2) == 25.f, "the recorded additions");
        require(experience("minecraft:zombie", 2) == 50.f, "a requirement on the mob, after the addition");
    }
}

// phase3-20261223/packs/broken_packs: at the start the official servers skip
// such a file and use the others of the same pack.
CIRCUIT_TEST("broken files of reloadable resources are skipped at the start") {
    const Pack pack;
    for (const auto* kind : {"recipe", "loot_table", "predicate", "item_modifier", "advancement"}) {
        pack.file(std::string("probe/") + kind + "/syntax.json", "{\"a\":");
        pack.file(std::string("probe/") + kind + "/fields.json", R"({"nope":1})");
        pack.file(std::string("probe/") + kind + "/list.json", R"([{"nope":1}])");
    }
    pack.file("probe/advancement/trigger.json", R"({"criteria":{"c":{"trigger":"minecraft:nope"}}})");
    pack.file("probe/advancement/orphan.json", R"({"parent":"probe:nope","criteria":{"c":{"trigger":"minecraft:impossible"}}})");
    pack.file("probe/advancement/empty.json", R"({"criteria":{}})");
    pack.file("probe/loot_table/self.json",
              R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:loot_table","value":"probe:self"}]}]})");
    pack.file("probe/loot_table/absent.json",
              R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:loot_table","value":"probe:nope"}]}]})");
    pack.file("probe/function/broken.mcfunction", "nope\n");
    pack.file("probe/loot_table/good.json", table(R"({"condition":"minecraft:random_chance","chance":1})"));
    pack.file("probe/advancement/good.json", R"({"criteria":{"c":{"trigger":"minecraft:impossible"}}})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto loaded = server::load_server_data(bundle, {jar, {pack.root}});
        require(loaded.has_value(), loaded ? "" : loaded.error());
        const auto& tables = loaded->game->reward_tables;
        require(tables.contains("probe:good") && !tables.contains("probe:syntax") && !tables.contains("probe:fields"),
                "the good table alone");
    }
}

} // namespace
} // namespace circuit::test::avatar
