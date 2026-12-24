// SPDX-License-Identifier: AGPL-3.0-only
// What a loot table reads from the entity a roll is about, and what an
// enchantment adds to the experience of a killed mob
// (phase3-20261223/packs/loot_conditions, enchantment_effects).
#include "advancement_trial.hpp"
#include "../../src/server/item_argument.hpp"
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
        const auto host = full_host(version, data);
        auto& h = *host;
        h.join();
        for (int i = 0; i < 3; ++i) h.tick();
        const auto diamonds = [&] {
            int n = 0;
            const auto owner = h.engine->player(player);
            const auto diamond = gameplay::items::by_name("minecraft:diamond");
            for (const auto& stack : owner->slots)
                if (!stack.empty() && stack.item == diamond) n += stack.count;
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

CIRCUIT_TEST("a pack's loot table replaces what a killed mob drops, and an enchantment its experience") {
    const Pack pack;
    for (const auto* kind : {"zombie", "cow", "silverfish"})
        pack.file("minecraft/loot_table/entities/" + std::string(kind) + ".json",
                  R"({"pools":[{"rolls":3,"entries":[{"type":"minecraft:item","name":"minecraft:diamond"}],
                      "conditions":[{"condition":"minecraft:killed_by_player"}]}]})");
    pack.file("minecraft/enchantment/looting.json", R"({"anvil_cost":4,"description":{"translate":"enchantment.minecraft.looting"},
        "max_cost":{"base":65,"per_level_above_first":9},"max_level":3,"min_cost":{"base":15,"per_level_above_first":9},
        "slots":["mainhand"],"supported_items":"#minecraft:enchantable/sword","weight":2,"effects":{"minecraft:mob_experience":[
            {"effect":{"type":"minecraft:add","value":70}}]}})");
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto data = pack.load(bundle);
        if (!data) continue;
        require(data->game->replaced_mob_tables == std::set<std::string, std::less<>>{
                    "minecraft:entities/cow", "minecraft:entities/silverfish", "minecraft:entities/zombie"}, "only the pack's");
        const auto sword = server::item_argument(bundle.protocol == 772 ? "diamond_sword[enchantments={looting:1}]" :
                                                                         "diamond_sword[enchantments={levels:{looting:1}}]",
            *protocol::ContentTables::for_protocol(bundle.protocol), Host(version, portal_rules).wire.components(),
            server::component_context(bundle, data->registries));
        require(sword.has_value(), "a sword");
        for (const auto* kind : {"zombie", "cow", "silverfish", "pig"}) for (bool enchanted : {false, true}) {
            const auto host = full_host(version, data);
            auto& h = *host;
            h.join();
            const auto run = [&](std::string_view command) {
                h.command(command);
                h.tick();
            };
            run("gamerule doMobSpawning false");
            run("difficulty normal"); // the world starts peaceful and keeps no zombie
            run("tp @s 0.5 0 0.5");
            h.confirm(2); // no animal is summoned for a player still on the way
            h.tick();
            run(std::format("summon {} 0.5 0 2{}", kind, std::string_view(kind) == "zombie" ? " {NoAI:1b}" : ""));
            h.tick({SetPlayerSlot{player, hotbar_first, enchanted ? sword->stack :
                                  ItemStack{gameplay::items::by_name("minecraft:diamond_sword").value(), 1}}});
            const auto count = [&] {
                std::pair<int, int> n{};
                const auto world = h.engine->dump(); // outlives the loop
                for (const auto& e : world.level(level).entities) {
                    if (e.kind == EntityKind::item) (e.item().stack.item == gameplay::items::by_name("minecraft:diamond") ? n.first : n.second) += e.item().stack.count;
                }
                return n;
            };
            // The strongest of them dies of the third blow at the latest.
            for (int blow = 0; blow < 5 && count() == std::pair{0, 0}; ++blow) {
                if (blow) for (int i = 0; i < 12; ++i) h.tick();
                const auto before = h.engine->dump();
                for (const auto& e : before.level(level).entities)
                    if (gameplay::entity_kind_name(e.kind) == "minecraft:" + std::string(kind))
                        h.tick({contracts::PlayerAttackAnimal{.player = player, .target = e.id, .charge_ticks = 40}});
            }
            const auto [diamonds, others] = count();
            if (std::string_view(kind) == "pig") require(!diamonds && others, "a table of the game");
            else require(diamonds == 3 && !others, "three of the pack's and nothing of the game's");
            int points = 0;
            const auto after = h.engine->dump();
            for (const auto& e : after.level(level).entities)
                if (e.kind == EntityKind::experience_orb) points += e.orb().experience * e.orb().orbs;
            require(enchanted ? points > 70 && points <= 75 : points > 0 && points <= 5, "seventy points more");
        }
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
