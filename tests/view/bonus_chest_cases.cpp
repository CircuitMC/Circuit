// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../../src/view/data_command.hpp"
#include "../../src/server/wire.hpp"
#include <circuit/protocol/content.hpp>
#include "../oracle/oracle_engine.hpp"
#include "../sim/saved_fixture.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>
#include <cstdlib>
#include <filesystem>

namespace circuit::test {
namespace {
using app::World;
struct BonusDirectory {
    std::filesystem::path path;
    BonusDirectory() {
        auto temp = (std::filesystem::temp_directory_path() / "circuit-bonus-XXXXXX").string();
        require(::mkdtemp(temp.data()), "new test world");
        path = temp;
    }
    ~BonusDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

app::Config bonus_settings(const char* version) {
    auto c = app::parse_config("entity-namespace=91f91fa4-1565-4d6d-bcf2-f40e708556a0\n"
                               "player-rules=v15\nbonus-chest=true\ngame-rule.spawnChunkRadius=0\n"
                               "omit-pristine-columns=true\nlog-sync-ticks=1\nseed=57\n");
    c.version = version;
    return c;
}

bool refused(auto operation) {
    try { operation(); } catch (const std::exception&) { return true; }
    return false;
}

std::shared_ptr<GameData> single_pool() {
    auto data = std::make_shared<GameData>();
    data->bonus_chest = {{1, {{items::apple, 1, 1, 1}}}};
    return data;
}

CIRCUIT_TEST("bonus chest accepts creation rules and keeps hardcore difficulty") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) for (bool hardcore : {false, true}) {
        const auto config = bonus_settings(version);
        const auto& bundle = config.bundle();
        runtime::EngineOptions options;
        options.chunk_lifecycle = runtime::ChunkLifecycle::live;
        options.overworld_floor_y = -61;
        options.data = single_pool();
        WorldDump fresh;
        fresh.entity_namespace = config.entity_namespace;
        fresh.next_entity_id = 1;
        fresh.host_rules.pvp = false;
        fresh.host_rules.hardcore = hardcore;
        if (hardcore) fresh.difficulty = max_difficulty;
        const auto sealed = runtime::with_bonus_chest(bundle, 57, options, fresh, 9);
        require(sealed.host_rules == fresh.host_rules && sealed.difficulty == fresh.difficulty &&
                sealed.overworld().block_entities.size() == 1, "host rules survive creation");
        require(refused([&] { (void)runtime::with_bonus_chest(bundle, 57, options, sealed, 9); }), "only once");
    }
}

CIRCUIT_TEST("bonus chest creation persists a one-time choice independently of the remaining inventory") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        BonusDirectory directory;
        auto c = bonus_settings(version);
        auto data = server::load_server_data(c.bundle(), {}).value();
        c.world = directory.path;
        require(refused([&] { c.set("bonus-chest", "false"); }), "duplicate setting");
        require(refused([&] { World denied(c, data, World::Open::prepare); }), "no table");
        require(!std::filesystem::exists(directory.path / "manifest"), "reject before creating world");
        data.game = single_pool();
        BlockPos chest;
        WorldDump initial;
        {
            World live(c, data, World::Open::play);
            initial = live.engine().dump();
            const auto& level = initial.overworld();
            require(!initial.time && initial.tickets.empty() && level.block_entities.size() == 1, "cold, no synthetic tick");
            chest = level.block_entities.at(0).first;
            const auto& be = level.block_entities.at(0).second;
            require(chunk_of(chest) == ChunkPos{} && chest.y == c.floor_y + 1 && be.loot && be.valid_loot(), "one sealed chest");
            const auto torch = registry_block("torch").raw();
            for (auto direction : horizontal_directions) {
                const auto next = chest.relative(direction);
                require(std::ranges::any_of(level.blocks, [&](auto& p) { return p.first == next && p.second == torch; }),
                        "every supported horizontal neighbor gets a torch, including column edges");
            }
            for (const auto& col : level.chunks) require(col.level == ChunkLevel::unloaded, "bootstrap column released");
        }
        c.bonus_chest = false;
        require(refused([&] { World wrong(c, data, World::Open::existing); }), "saved decision wins");
        c.bonus_chest.reset();
        {
            World sealed(c, data, World::Open::existing);
            require(sealed.engine().dump() == initial, "reopen without regenerating layout or seed");
        }
        {
            World play(c, data, World::Open::play);
            play.commands().admit(ticket(1024, chunk_of(chest), 0)).value();
            play.advance();
            play.commands().admit(place(chest, blocks::air())).value();
            play.advance();
            require(play.engine().dump().overworld().block_entities.empty(), "chest broken");
            play.save(1025, World::SavePoint::shutdown);
        }
        c.bonus_chest = true;
        World restored(c, data, World::Open::existing);
        require(restored.engine().dump().overworld().block_entities.empty(), "breakage never requests another bonus");
    }
}

CIRCUIT_TEST("a sealed chest opens at the accepted inventory operation with identical strict and oracle effects") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto config = bonus_settings(version);
        const auto& bundle = config.bundle();
        runtime::EngineOptions options;
        options.chunk_lifecycle = runtime::ChunkLifecycle::live;
        options.overworld_floor_y = -61;
        options.overworld_spawn = {-1, -61, -1};
        const auto data = single_pool();
        options.data = data;
        WorldDump fresh;
        fresh.entity_namespace = config.entity_namespace;
        fresh.next_entity_id = 1;
        const auto sealed = runtime::with_bonus_chest(bundle, 57, options, fresh, 9);
        require(refused([&] { (void)runtime::with_bonus_chest(bundle, 57, options, sealed, 9); }), "creation only");
        const auto& [pos, original] = sealed.overworld().block_entities.at(0);
        require(chunk_of(pos) == ChunkPos{-1, -1}, "negative spawn column");
        const auto expected = gameplay::detail::bonus_contents(data.get(), original.loot);
        const auto slot = std::ranges::find(expected, ItemStack{items::apple, 1});
        require(slot != expected.end() && std::ranges::count(expected, ItemStack{}) == 26, "one generated apple");
        const auto index = static_cast<std::uint8_t>(slot - expected.begin());
        auto absent = options;
        absent.data.reset();
        for (const auto& create : {runtime::strict_engine_factory(), oracle::oracle_engine_factory()})
            require(refused([&] { (void)create(bundle, 57, absent, &sealed); }), "reject missing table at restore");
        auto strict = runtime::strict_engine_factory()(bundle, 57, options, &sealed);
        auto reference = oracle::oracle_engine_factory()(bundle, 57, options, &sealed);
        Admissions admit;
        const auto step = [&](CommandBody command) {
            const auto commands = admit({command});
            strict->advance(commands);
            reference->advance(commands);
            const auto a = strict->dump();
            require(a == reference->dump(), "same state");
            return a.overworld().block_entities.at(0).second;
        };
        require(step(ticket(1042, chunk_of(pos), 0)).loot == original.loot, "loading is not opening");
        require(step(InsertItem{pos, index, {items::stick, 1}}).loot == original.loot, "rejection leaves the seed untouched");
        const auto opened = step(InsertItem{pos, index, {items::apple, 1}});
        require(!opened.loot && opened.slots.at(index) == ItemStack{items::apple, 2}, "merge into the actual draw");
        require(step(InsertItem{pos, index, {}, true}).slots == std::vector<ItemStack>(27), "clearing cannot draw twice");
        data->bonus_chest.front().entries.front().weight = 0;
        require(!has_bonus_loot(data.get()), "reject invalid weights");
        data->bonus_chest.front().entries.front().weight = 1;
        data->bonus_chest.front().rolls = 28;
        require(!has_bonus_loot(data.get()), "reject excess rolls");
    }
}

CIRCUIT_TEST("named chest tables reproduce the observed seeded slot and count layouts") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto config = bonus_settings(version);
        const auto& bundle = config.bundle();
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        // A committed inventory read on each official release, followed
        // by a block data query. Empty slots are implicit in these lists.
        const auto slots = [&](std::string name, std::int64_t seed, std::string_view expected) {
            DeferredLoot table{DeferredLoot::Table::named, seed, name};
            require(can_open_loot(data.game.get(), table), name + " is available");
            const auto contents = gameplay::detail::bonus_contents(data.game.get(), table);
            std::string actual;
            for (std::size_t i = 0; i < contents.size(); ++i) {
                if (contents[i].empty()) continue;
                actual += std::to_string(i) + ":" + std::string(items::info(contents[i].item)->name.substr(10)) +
                          "*" + std::to_string(contents[i].count) + " ";
            }
            require(actual == expected, name + " with seed " + std::to_string(seed) + ": " + actual);
        };
        slots("minecraft:chests/nether_bridge", 57,
              "7:diamond*1 8:saddle*1 13:obsidian*1 22:obsidian*2 25:obsidian*1 ");
        slots("minecraft:chests/nether_bridge", -109,
              "5:gold_ingot*1 11:saddle*1 17:gold_ingot*2 ");
        slots("minecraft:chests/nether_bridge", 42361,
              "4:gold_ingot*1 8:nether_wart*3 10:gold_ingot*1 14:gold_ingot*1 20:gold_ingot*1 21:nether_wart*4 25:gold_ingot*1 ");
        slots("minecraft:chests/abandoned_mineshaft", 57,
              "0:glow_berries*3 1:bread*2 2:torch*1 3:rail*1 4:torch*1 5:iron_ingot*2 6:lapis_lazuli*1 7:lapis_lazuli*1 8:lapis_lazuli*1 9:lapis_lazuli*1 10:torch*1 11:enchanted_book*1 12:bread*1 13:rail*2 14:lapis_lazuli*2 15:torch*1 16:rail*1 17:lapis_lazuli*1 18:rail*4 19:lapis_lazuli*1 20:torch*1 21:glow_berries*3 22:torch*1 23:torch*1 24:torch*1 25:torch*1 26:iron_ingot*1 ");
        slots("minecraft:chests/abandoned_mineshaft", -109,
              "0:detector_rail*1 2:coal*1 4:rail*1 5:glow_berries*2 6:gold_ingot*1 9:rail*1 10:rail*1 11:gold_ingot*1 12:rail*2 13:glow_berries*1 14:enchanted_book*1 15:gold_ingot*1 17:glow_berries*1 18:pumpkin_seeds*1 19:rail*2 22:rail*4 23:coal*7 24:glow_berries*1 26:pumpkin_seeds*1 ");
        slots("minecraft:chests/abandoned_mineshaft", 42361,
              "0:glow_berries*1 7:torch*1 10:torch*1 11:glow_berries*5 12:torch*13 13:torch*1 14:redstone*2 17:activator_rail*1 22:torch*1 23:activator_rail*1 25:name_tag*1 26:redstone*5 ");
        slots("minecraft:chests/igloo_chest", 57,
              "4:wheat*1 10:golden_apple*1 19:rotten_flesh*1 24:wheat*2 ");
        slots("minecraft:chests/igloo_chest", -109,
              "0:gold_nugget*1 1:coal*1 3:gold_nugget*1 6:wheat*1 7:wheat*1 10:wheat*2 15:rotten_flesh*1 17:gold_nugget*1 18:wheat*1 19:golden_apple*1 22:coal*1 23:coal*1 24:coal*1 ");
        slots("minecraft:chests/igloo_chest", 42361,
              "2:gold_nugget*2 5:coal*1 6:coal*1 9:coal*1 12:golden_apple*1 18:apple*1 19:coal*1 21:gold_nugget*1 25:coal*1 26:apple*1 ");
        slots("minecraft:chests/ancient_city_ice_box", 57,
              "1:packed_ice*1 4:suspicious_stew*1 7:snowball*1 9:packed_ice*1 12:snowball*2 14:snowball*1 15:snowball*1 17:packed_ice*1 20:packed_ice*1 21:suspicious_stew*1 22:snowball*1 23:snowball*2 24:suspicious_stew*1 25:snowball*1 ");
        slots("minecraft:chests/ancient_city_ice_box", -109,
              "0:snowball*1 4:baked_potato*1 6:baked_potato*5 8:golden_carrot*2 11:baked_potato*2 12:snowball*1 13:baked_potato*1 15:snowball*3 18:baked_potato*2 19:baked_potato*1 21:baked_potato*1 22:golden_carrot*1 23:baked_potato*1 24:baked_potato*1 25:snowball*1 ");
        slots("minecraft:chests/ancient_city_ice_box", 42361,
              "0:suspicious_stew*1 1:suspicious_stew*1 2:snowball*2 3:suspicious_stew*1 4:snowball*1 5:suspicious_stew*1 6:suspicious_stew*1 7:suspicious_stew*1 8:golden_carrot*3 9:suspicious_stew*1 10:suspicious_stew*1 11:suspicious_stew*1 12:suspicious_stew*1 13:suspicious_stew*1 14:snowball*1 15:suspicious_stew*1 16:suspicious_stew*1 17:snowball*1 18:suspicious_stew*1 19:suspicious_stew*1 20:snowball*1 21:suspicious_stew*1 22:suspicious_stew*1 23:suspicious_stew*1 24:suspicious_stew*1 25:golden_carrot*3 26:suspicious_stew*1 ");
        slots("minecraft:chests/ruined_portal", 57,
              bundle.protocol == 769 ? "1:golden_pickaxe*1 6:obsidian*1 8:golden_boots*1 11:obsidian*1 12:gold_nugget*11 13:gold_nugget*3 16:golden_axe*1 20:obsidian*1 21:golden_hoe*1 23:gold_nugget*7 " : "5:golden_boots*1 7:gold_nugget*18 14:golden_axe*1 15:golden_hoe*1 17:lodestone*1 18:obsidian*1 19:gold_nugget*3 20:lodestone*1 21:golden_pickaxe*1 24:obsidian*1 25:obsidian*1 ");
        slots("minecraft:chests/ruined_portal", -109,
              bundle.protocol == 769 ? "2:fire_charge*1 4:iron_nugget*9 6:flint*2 9:golden_pickaxe*1 10:golden_hoe*1 11:obsidian*1 14:flint*3 15:flint*1 17:flint*1 18:golden_chestplate*1 19:obsidian*1 22:iron_nugget*1 " : "2:golden_hoe*1 3:iron_nugget*3 4:obsidian*1 7:flint*2 8:flint*1 10:flint*1 12:flint*1 13:iron_nugget*2 16:fire_charge*1 18:golden_chestplate*1 19:iron_nugget*5 22:flint*2 23:obsidian*1 26:golden_pickaxe*1 ");
        slots("minecraft:chests/ruined_portal", 42361,
              bundle.protocol == 769 ? "0:fire_charge*1 2:gold_block*1 3:golden_sword*1 4:flint*1 5:flint*1 7:fire_charge*1 9:golden_helmet*1 11:flint*1 12:gold_block*1 17:iron_nugget*8 23:iron_nugget*1 24:flint*1 25:iron_nugget*6 26:golden_leggings*1 " : "0:golden_sword*1 1:gold_block*1 2:iron_nugget*13 3:golden_helmet*1 7:gold_block*1 8:golden_leggings*1 10:flint*2 12:fire_charge*1 13:fire_charge*1 14:iron_nugget*1 16:lodestone*1 20:iron_nugget*1 22:flint*2 23:lodestone*1 ");
        slots("minecraft:chests/end_city_treasure", 57,
              "1:iron_ingot*1 2:diamond_leggings*1 3:iron_ingot*2 8:beetroot_seeds*1 9:iron_pickaxe*1 11:iron_ingot*3 14:iron_ingot*1 17:iron_ingot*3 ");
        slots("minecraft:chests/end_city_treasure", -109,
              "0:gold_ingot*1 5:iron_ingot*1 8:iron_ingot*1 10:iron_helmet*1 11:iron_ingot*1 12:gold_ingot*1 13:iron_ingot*1 14:iron_sword*1 15:spire_armor_trim_smithing_template*1 18:diamond_horse_armor*1 25:iron_chestplate*1 ");
        slots("minecraft:chests/end_city_treasure", 42361,
              "2:beetroot_seeds*1 3:diamond_pickaxe*1 8:diamond_leggings*1 9:diamond*1 10:diamond*1 17:beetroot_seeds*7 18:diamond*1 19:diamond*3 22:saddle*1 24:beetroot_seeds*1 25:iron_leggings*1 ");
        slots("minecraft:chests/pillager_outpost", 57,
              "1:wheat*2 3:wheat*1 4:carrot*1 5:goat_horn*1 6:wheat*2 7:potato*1 8:string*2 9:potato*1 11:crossbow*1 12:carrot*2 15:experience_bottle*1 17:dark_oak_log*1 18:carrot*1 20:potato*2 21:string*2 26:dark_oak_log*1 ");
        slots("minecraft:chests/pillager_outpost", -109,
              "0:carrot*3 2:dark_oak_log*1 4:goat_horn*1 5:dark_oak_log*1 6:dark_oak_log*1 7:wheat*1 9:dark_oak_log*1 10:carrot*2 11:dark_oak_log*1 12:dark_oak_log*2 13:experience_bottle*1 17:dark_oak_log*2 21:iron_ingot*1 22:wheat*1 25:wheat*3 ");
        slots("minecraft:chests/pillager_outpost", 42361,
              "1:carrot*1 2:wheat*1 3:dark_oak_log*1 4:dark_oak_log*2 7:wheat*2 8:dark_oak_log*1 10:wheat*4 13:dark_oak_log*1 14:wheat*1 15:experience_bottle*1 18:dark_oak_log*1 19:iron_ingot*1 20:iron_ingot*1 21:carrot*3 22:dark_oak_log*1 23:goat_horn*1 24:iron_ingot*1 25:crossbow*1 26:dark_oak_log*1 ");
        slots("minecraft:chests/trial_chambers/reward_ominous", 57,
              "1:wind_charge*3 2:enchanted_golden_apple*1 5:diamond*1 6:emerald*2 7:wind_charge*3 9:wind_charge*6 10:emerald*3 11:wind_charge*1 13:wind_charge*3 18:wind_charge*1 23:wind_charge*1 25:wind_charge*3 26:diamond*1 ");
        slots("minecraft:chests/trial_chambers/reward_ominous", -109,
              "4:diamond_chestplate*1 6:emerald*7 9:wind_charge*10 10:emerald*1 11:wind_charge*5 14:flow_armor_trim_smithing_template*1 15:wind_charge*1 17:wind_charge*3 18:emerald*1 22:emerald*1 ");
        slots("minecraft:chests/trial_chambers/reward_ominous", 42361,
              "6:wind_charge*3 9:wind_charge*1 12:wind_charge*4 18:wind_charge*1 19:flow_armor_trim_smithing_template*1 21:wind_charge*4 25:wind_charge*9 26:emerald_block*1 ");
    }
}

CIRCUIT_TEST("a comparator reading a mineshaft cart rolls the observed slots including its stored enchantment") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto config = bonus_settings(version);
        const auto& bundle = config.bundle();
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        const auto& rules = *data.game;
        const DeferredLoot loot{DeferredLoot::Table::named, 3571, "minecraft:chests/abandoned_mineshaft"};
        require(can_open_loot(&rules, loot) && rules.trident.riptide && rules.enchantments_of,
                "mineshaft loot and registry are available");
        const auto rolled = gameplay::detail::bonus_contents(&rules, loot, 27);
        std::vector<ItemStack> expected(27);
        expected[0] = expected[22] = {items::pumpkin_seeds, 1};
        expected[1] = {items::torch, 2};
        expected[6] = expected[11] = {items::torch, 1};
        expected[5] = expected[20] = expected[25] = {items::rail, 2};
        expected[7] = expected[14] = {items::rail, 1};
        expected[16] = {items::bread, 1};
        expected[21] = {items::rail, 3};
        expected[8] = {items::enchanted_book, 1};
        expected[8].components = rolled.at(8).components;
        const auto enchantments = rules.enchantments_of(expected[8].components, true);
        require(rolled == expected && enchantments.size() == 1 &&
                enchantments.front().first == *rules.trident.riptide && enchantments.front().second == 1,
                "both releases, summoned sealed cart resting on a detector next to a comparator");

        // With no private seed, reset the table to salt 17 in a seed-zero
        // world. The second cart continues after the first slot shuffle.
        const auto& table = *rules.reward_tables.at(loot.key);
        require(table.sequence() == loot.key, "abandoned mineshaft uses its own sequence");
        RewardRandom draws;
        draws.named = RandomSequence::create(0, table.sequence_hash(), {.salt = 17});
        // Send the same rolls through real detector reads. A private seed
        // leaves the shared sequence untouched, even across a restart.
        saved::Host h(version, DimensionId::overworld);
        h.options.data = data.game;
        auto field = h.step({SetGameRule{"doMobSpawning", 0}});
        field.level(h.level).sequences.emplace_back(table.sequence(), *draws.named);
        h.open(field);
        const auto detector = [&](int x, std::int64_t seed) {
            const BlockPos rail{x, 64, 7};
            const auto reader = rail.relative(Direction::east);
            const auto before = h.step({place(rail.relative(Direction::down), blocks::stone()),
                                        place(reader.relative(Direction::down), blocks::stone()),
                                        place(rail, blocks::rail(blocks::RailKind::detector)),
                                        place(reader, blocks::comparator(Direction::east))});
            SummonEntity cart{"minecraft:chest_minecart", {x + .5, 64.0625, 7.5}, {}};
            cart.cart.emplace().slots.resize(27);
            cart.cart->loot = VehicleLoot{loot.key, seed};
            h.step({cart});
            for (int tick = 0; tick < 5; ++tick) h.step();
            h.saved_step();
            const auto body = h.strict->entity(h.level, {before.next_entity_id});
            require(body && body->vehicle_load() && !body->vehicle_load()->loot, "detector read survived restore");
            require(body->vehicle_load()->slots == expected, "recorded cart contents after the comparator read");
        };
        detector(3, loot.seed);
        auto shared = loot;
        shared.seed = 0;
        expected.assign(27, {});
        for (int i : {2, 4, 6, 22}) expected[i] = {items::activator_rail, 1};
        for (int i : {5, 13}) expected[i] = {items::powered_rail, 2};
        for (int i : {9, 10, 11, 16, 24, 26}) expected[i] = {items::glow_berries, 1};
        expected[14] = expected[15] = {items::melon_seeds, 1};
        expected[17] = {items::golden_apple, 1};
        require(gameplay::detail::reward_contents(&rules, shared, 27, draws) == expected, "first cart");
        detector(7, 0);
        expected.assign(27, {});
        expected[0] = expected[23] = {items::beetroot_seeds, 1};
        expected[3] = {items::pumpkin_seeds, 2};
        expected[5] = {items::pumpkin_seeds, 1};
        expected[7] = {items::torch, 4};
        expected[8] = {items::torch, 5};
        expected[9] = {items::name_tag, 1};
        for (int i : {10, 14, 20, 26}) expected[i] = {items::torch, 2};
        for (int i : {11, 13, 24, 25}) expected[i] = {items::torch, 1};
        for (int i : {12, 18, 19}) expected[i] = {items::iron_ingot, 1};
        expected[15] = expected[21] = {items::bread, 1};
        require(gameplay::detail::reward_contents(&rules, shared, 27, draws) == expected, "second cart");
        detector(11, 0);
    }
}

CIRCUIT_TEST("spawn bonus table uses the observed positive and negative seed slot layouts") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto config = bonus_settings(version);
        const auto& bundle = config.bundle();
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(bundle, {jar, {}}).value();
        require(has_bonus_loot(data.game.get()), "official table is available");
        // Both releases, /setblock with LootTableSeed followed by an
        // inventory predicate and /data get block. Includes every empty slot.
        using namespace items;
        const auto slots = [&](std::int64_t seed) {
            return gameplay::detail::bonus_contents(data.game.get(), {DeferredLoot::Table::spawn_bonus_chest, seed});
        };
        std::vector<ItemStack> positive(27), negative(27);
        for (int n : {0, 17}) positive[n] = {bread, 1};
        for (int n : {2, 21}) positive[n] = {oak_log, 1};
        for (int n : {11, 15}) positive[n] = {salmon, 1};
        for (int n : {13, 25}) positive[n] = {mangrove_log, 1};
        for (int n : {5, 19, 24, 26}) positive[n] = {stick, 1};
        positive[4] = {wooden_axe, 1};
        positive[12] = {stick, 2};
        positive[20] = {stone_pickaxe, 1};
        require(slots(1) == positive, "positive seed");
        negative[4] = {oak_planks, 1};
        negative[5] = {spruce_log, 1};
        negative[6] = {bread, 1};
        negative[8] = {oak_planks, 2};
        for (int n : {11, 20, 23}) negative[n] = {acacia_log, 1};
        negative[14] = {salmon, 1};
        negative[15] = {wooden_pickaxe, 1};
        negative[17] = {wooden_axe, 1};
        negative[18] = {apple, 1};
        negative[24] = {mangrove_log, 1};
        require(slots(-57) == negative, "negative seed");
    }
}

CIRCUIT_TEST("bonus chest inspections are atomic, deduplicated and reflected in later block queries") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto config = bonus_settings(version);
        const auto& bundle = config.bundle();
        runtime::EngineOptions options;
        options.chunk_lifecycle = runtime::ChunkLifecycle::live;
        options.overworld_floor_y = -61;
        options.overworld_spawn = {0, -61, 0};
        options.data = single_pool();
        WorldDump fresh;
        fresh.entity_namespace = config.entity_namespace;
        fresh.next_entity_id = 1;
        const auto sealed = runtime::with_bonus_chest(bundle, 57, options, fresh, 9);
        const auto& [pos, original] = sealed.overworld().block_entities.at(0);
        auto engine = runtime::strict_engine_factory()(bundle, 57, options, &sealed);
        engine->advance({{1, AddTicket{1, {}, 0, TicketType::unknown, 33}}});
        const server::Wire wire(bundle.protocol);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const auto raw = view::block_data_source(original, gameplay::BlockState::of(original.kind), pos, tables, wire);
        require(raw && raw->find("LootTable") && raw->find("LootTableSeed") &&
                raw->find("LootTableSeed")->integer() == original.loot.seed && !raw->find("Items"), "raw query stays sealed");
        const std::array online{server::CommandPlayer{{1,1}, "alice", {8.5, 2, 6.5}, 1}};
        const std::map<std::string, std::int32_t> rules;
        server::CommandSource source{{8,2,6}, bundle, {}, rules, *engine, 0, 2, false, DimensionId::overworld,
                                     nullptr, {true,"alice",online}};
        source.inspect = [](auto, const auto&, const auto&) -> std::optional<int> { return {}; };
        source.read_block = [&](const auto& box, gameplay::BlockState, BlockPos at, std::string_view) {
            return view::block_data_source(box, gameplay::BlockState::of(box.kind), at, tables, wire);
        };
        const server::Functions functions;
        const auto at = std::to_string(pos.x) + " " + std::to_string(pos.y) + " " + std::to_string(pos.z);
        const auto check = " if items block " + at + " container.* apple";
        const auto chain = "execute" + check + check + " if data block " + at + " Items run setblock 1 2 3 glass";
        CommandQueue queue(2, 2);
        require(!functions.execute(chain, source, queue) && queue.drain().empty(), "a missing table never reveals");
        source.inventory_data = options.data.get();
        CommandQueue short_queue(1, 2);
        require(!functions.execute(chain, source, short_queue) && short_queue.drain().empty(), "cannot admit half a chain");
        require(engine->dump().overworld().block_entities.at(0).second == original, "preflight is read-only");
        require(functions.execute(chain, source, queue).has_value(), "two item inspections and a block query");
        const auto commands = queue.drain();
        require(commands.size() == 2 && commands[0].body == CommandBody{ResolveLoot{pos, original.loot.seed}} &&
                contracts::holds_alternative<SetBlock>(commands[1].body), "one draw before the accepted placement");
        engine->advance(commands);
        const auto after = engine->dump();
        const auto& box = after.overworld().block_entities.at(0).second;
        require(!box.loot && box.slots == gameplay::detail::bonus_contents(options.data.get(), original.loot), "draw committed");
        const auto open = view::block_data_source(box, gameplay::BlockState::of(box.kind), pos, tables, wire);
        require(open && open->find("Items") && !open->find("LootTable") && !open->find("LootTableSeed"), "seal cleared");
        engine->advance({{4, ResolveLoot{pos, original.loot.seed}}});
        require(engine->dump().overworld().block_entities.at(0).second == box, "consumed seed cannot reopen");
    }
}
} // namespace
} // namespace circuit::test
