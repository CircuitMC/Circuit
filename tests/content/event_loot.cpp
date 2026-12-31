// SPDX-License-Identifier: AGPL-3.0-only
#include "../sim/species_scene.hpp"
#include "../support/density_pack.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/item_argument.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>

namespace circuit::test {
namespace {

constexpr PlayerKey alex{7, 19};
constexpr std::uint64_t seed = 57;

struct Scene {
    const VersionBundle& bundle;
    runtime::EngineOptions options;
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    Scene(const VersionBundle& b, const std::shared_ptr<const GameData>& game) : bundle(b) {
        options.data = game;
        WorldDump initial;
        initial.entity_namespace = {77, 78};
        initial.next_entity_id = 1;
        open(initial);
        step({ticket(1, {}, 0), SetGameRule{"randomTickSpeed", 0}});
        step({PlayerPresence{alex, {8.5, 32, 8.5}}, PlayerMode{alex, 0}});
    }
    void open(const WorldDump& state) {
        strict = runtime::strict_engine_factory()(bundle, seed, options, &state);
        oracle = oracle::oracle_engine_factory()(bundle, seed, options, &state);
    }
    WorldDump step(std::vector<CommandBody> input) {
        const auto batch = admit(std::move(input));
        strict->advance(batch);
        oracle->advance(batch);
        auto state = strict->dump();
        require(strict->trace() == oracle->trace() && strict->changes() == oracle->changes() &&
                strict->events() == oracle->events() && strict->persistence() == oracle->persistence() &&
                state == oracle->dump(), "event loot, draws and changes agree each tick");
        return state;
    }
};

template<class Run>
void releases(const DensityPack& pack, Run run) {
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(b.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(b, {jar, {pack.root}}).value();
        run(b, data);
    }
}

// Authored pack inputs exercise the event paths independently of the
// official recordings of item_drop_piston, tnt_drops and composter_break.
CIRCUIT_TEST("event loot uses modeled block tables for mining, pistons and TNT") {
    DensityPack pack;
    const std::string path = "data/minecraft/loot_table/blocks/";
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")},
        {path + "redstone_wire.json", R"({"type":"minecraft:block","pools":[{"rolls":1,
            "entries":[{"type":"minecraft:item","name":"minecraft:apple"}]}]})"},
        {path + "slime_block.json", R"({"type":"minecraft:block","random_sequence":"lab:slime","pools":[{"rolls":1,
            "entries":[{"type":"minecraft:item","name":"minecraft:diamond"}]}]})"}};
    pack.save();
    releases(pack, [](const VersionBundle& b, const server::ServerData& data) {
        const auto silk = server::item_argument(b.protocol == 769 ? "diamond_pickaxe[enchantments={levels:{silk_touch:1}}]"
                                                                 : "diamond_pickaxe[enchantments={silk_touch:1}]",
            *protocol::ContentTables::for_protocol(b.protocol), *protocol::ComponentCodec::for_protocol(b.schema.component_schema),
            data.components).value().stack;
        Scene scene(b, data.game);
        constexpr BlockPos a{2, 32, 2}, g{6, 32, 2}, c{10, 32, 2}, s{14, 32, 2};
        scene.step({place(a, blocks::stone()), place(g, blocks::glass()), place(c, blocks::composter(8)),
                    place(s, blocks::slime()), SetPlayerSlot{alex, 36, silk}});
        auto state = scene.step({PlayerBreak{alex, a, true}, PlayerBreak{alex, g, true}, PlayerMode{alex, 1}, PlayerBreak{alex, s, false}});
        require(count_items(state, items::stone) == 1 && count_items(state, items::glass) == 1 &&
                count_items(state, items::cobblestone) == 0, "the official Silk Touch branches");
        require(state_at(state, s).is_air() && count_items(state, items::diamond) == 0 &&
                std::ranges::none_of(state.overworld().sequences, [](const auto& row) { return row.first == "lab:slime"; }),
                "creative removal skips the table");
        scene.step({PlayerMode{alex, 0}, SetPlayerSlot{alex, 36, {}}, place(a, blocks::stone()), place(g, blocks::glass())});
        state = scene.step({PlayerBreak{alex, a, true}, PlayerBreak{alex, g, true}, PlayerBreak{alex, c, true}});
        require(count_items(state, items::glass) == 1 && count_items(state, items::cobblestone) == 0 &&
                count_items(state, items::composter) == 1 && count_items(state, items::bone_meal) == 1,
                "empty result, harvest gate and ready composter");
        scene.step({place({4, 31, 12}, blocks::stone()), place({3, 32, 12}, blocks::piston(Direction::east)),
                    place({4, 32, 12}, blocks::wire())});
        state = scene.step({place({2, 32, 12}, blocks::redstone_block())});
        require(count_items(state, items::apple) == 1 && !count_items(state, items::redstone), "piston destroys dust");
        state = scene.step({place(s, blocks::slime()), SetGameRule{"tntExplosionDropDecay", 1}});
        auto& bomb = state.level(DimensionId::overworld).entities.emplace_back(EntityKind::primed_tnt);
        bomb.position = {14.5, 33, 2.5};
        bomb.on_ground = true;
        bomb.assign_spawn_id({state.next_entity_id++});
        bomb.uuid = {21, bomb.id.value};
        bomb.tnt().fuse = 1;
        scene.open(state);
        state = scene.step({});
        require(state_at(state, s).is_air() && count_items(state, items::diamond) == 1,
                "the table has no decay function");
    });
}

CIRCUIT_TEST("event loot keeps the breaker and level conditions in a nested block table") {
    DensityPack pack;
    const std::string nested = R"({"type":"minecraft:block","pools":[{"rolls":1,
        "entries":[{"type":"minecraft:loot_table","value":"lab:break"}]}]})";
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")},
        {"data/minecraft/loot_table/blocks/slime_block.json", nested},
        {"data/minecraft/loot_table/blocks/redstone_wire.json", nested},
        {"data/lab/loot_table/break.json", R"({"pools":[
            {"rolls":1,"conditions":[{"condition":"entity_properties","entity":"this","predicate":{}}],
             "entries":[{"type":"item","name":"apple"}]},
            {"rolls":1,"conditions":[{"condition":"time_check","value":{"min":17000,"max":19000}},
                                     {"condition":"weather_check","raining":false}],
             "entries":[{"type":"item","name":"diamond"}]}]})"}};
    pack.save();
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto data = server::load_server_data(b, {{}, {pack.root}}).value();
        Scene scene(b, data.game);
        constexpr BlockPos pos{2, 32, 2};
        scene.step({SetDayTime{18000}, place(pos, blocks::slime()), place({4, 31, 12}, blocks::stone()),
                    place({3, 32, 12}, blocks::piston(Direction::east)), place({4, 32, 12}, blocks::wire())});
        auto state = scene.step({PlayerBreak{alex, pos, true}});
        require(count_items(state, items::apple) == 1 && count_items(state, items::diamond) == 1, "player in a dry night");
        state = scene.step({place({2, 32, 12}, blocks::redstone_block())});
        require(count_items(state, items::apple) == 1 && count_items(state, items::diamond) == 2, "piston has no breaker");
    }
}

CIRCUIT_TEST("event loot applies all three Fortune formulas in nested block pools in draw order") {
    DensityPack pack;
    const std::string direct = R"({"type":"minecraft:block","random_sequence":"lab:bonus","pools":[{"rolls":1,
        "entries":[{"type":"minecraft:item","name":"minecraft:coal","functions":[
            {"function":"minecraft:apply_bonus","enchantment":"minecraft:fortune","formula":"minecraft:ore_drops"},
            {"function":"minecraft:apply_bonus","enchantment":"minecraft:fortune","formula":"minecraft:uniform_bonus_count",
             "parameters":{"bonusMultiplier":2}},
            {"function":"minecraft:apply_bonus","enchantment":"minecraft:fortune","formula":"minecraft:binomial_with_bonus_count",
             "parameters":{"extra":1,"probability":0.5}}]}]}]})";
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")},
        {"data/minecraft/loot_table/blocks/dirt.json", direct},
        {"data/minecraft/loot_table/blocks/gravel.json", R"({"type":"minecraft:block","random_sequence":"lab:bonus",
            "pools":[{"rolls":1,"entries":[{"type":"minecraft:loot_table","value":"minecraft:blocks/dirt"}]}]})"}};
    pack.save();
    releases(pack, [](const VersionBundle& b, const server::ServerData& data) {
        const auto fortune = server::item_argument(b.protocol == 769 ? "iron_shovel[enchantments={levels:{fortune:3}}]"
                                                                    : "iron_shovel[enchantments={fortune:3}]",
            *protocol::ContentTables::for_protocol(b.protocol), *protocol::ComponentCodec::for_protocol(b.schema.component_schema),
            data.components).value().stack;
        const auto& game = *data.game;
        const auto& direct = game.block_loot.at(*registry::find_block(b.schema.content_release, "minecraft:dirt"));
        const auto& nested = game.block_loot.at(*registry::find_block(b.schema.content_release, "minecraft:gravel"));
        for (const auto& tool : {ItemStack{}, fortune}) {
            auto first = RandomSequence::create(seed, direct.sequence_hash, {}), second = first;
            loot::BreakContext ctx;
            ctx.data = &game;
            ctx.tool = tool;
            ctx.enchantment_level = [&](std::uint32_t id) { return game.enchantment_level(tool, id); };
            for (int i = 0; i < 32; ++i) {
                ctx.random = &first;
                const auto plain = loot::drops(direct, ctx);
                ctx.random = &second;
                require(plain && plain->size() == 1 && loot::drops(nested, ctx) == plain && first == second,
                        "same coal and saved sequence as the inline pool");
            }
        }
    });
}

ItemStack dropped(const WorldDump& state, std::uint16_t item) {
    for (const auto& e : state.overworld().entities)
        if (e.kind == EntityKind::item && e.item().stack.item == item) return e.item().stack;
    return {};
}

CIRCUIT_TEST("event loot leaves a named container's plain replacement unnamed") {
    DensityPack pack;
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")},
        {"data/minecraft/loot_table/blocks/barrel.json", R"({"type":"minecraft:block","pools":[{"rolls":1,
            "entries":[{"type":"minecraft:item","name":"minecraft:stick"}]}]})"},
        {"data/minecraft/loot_table/blocks/chest.json", R"({"type":"minecraft:block","pools":[{"rolls":1,
            "entries":[{"type":"minecraft:item","name":"minecraft:diamond","functions":[{"function":"minecraft:copy_components",
            "source":"block_entity","include":["minecraft:custom_name"]}]}]},
            {"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:emerald"}]}]})"}};
    pack.save();
    releases(pack, [](const VersionBundle& b, const server::ServerData& data) {
        Scene scene(b, data.game);
        constexpr BlockPos pos{2, 32, 2};
        auto state = scene.step({place(pos, blocks::barrel(Direction::up)), insert(pos, 3, items::apple, 2)});
        for (auto& [at, be] : state.level(DimensionId::overworld).block_entities)
            if (at == pos) be.components = named(items::barrel, 1, "Store", 0, b.protocol).components;
        scene.open(state);
        state = scene.step({PlayerBreak{alex, pos, true}});
        require(dropped(state, items::stick) == ItemStack{items::stick, 1} && !count_items(state, items::barrel) &&
                count_items(state, items::apple) == 2, "only the table's stick and the loose apples");
        state = scene.step({place(pos, blocks::chest(Direction::north))});
        const auto patch = named(items::chest, 1, "Store", 0, b.protocol).components;
        for (auto& [at, be] : state.level(DimensionId::overworld).block_entities)
            if (at == pos) be.components = patch;
        scene.open(state);
        state = scene.step({PlayerBreak{alex, pos, true}});
        require(dropped(state, items::diamond).components == patch && dropped(state, items::emerald) == ItemStack{items::emerald, 1},
                "only the diamond asks for the chest's name");
    });
}

CIRCUIT_TEST("event loot copies selected components before removal and keeps container slots separate") {
    DensityPack pack;
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")}};
    pack.save();
    constexpr BlockPos box{2, 32, 2}, barrel{6, 32, 2}, other{10, 32, 2};
    releases(pack, [&](const VersionBundle& b, const server::ServerData& data) {
        for (const bool creative : {false, true}) {
            Scene scene(b, data.game);
            auto state = scene.step({place(box, blocks::shulker_box(Direction::up)), place(barrel, blocks::barrel(Direction::up)),
                                     place(other, blocks::shulker_box(Direction::up)), insert(box, 26, items::diamond, 3),
                                     insert(barrel, 7, items::apple, 4)});
            const auto patch = named(items::barrel, 1, "Store", 0, b.protocol).components;
            for (auto& [pos, be] : state.level(DimensionId::overworld).block_entities)
                if (pos == box || pos == barrel) be.components = patch;
            scene.open(state);
            state = scene.step({PlayerMode{alex, static_cast<std::uint8_t>(creative)}, PlayerBreak{alex, box, !creative},
                                PlayerBreak{alex, other, !creative}, PlayerBreak{alex, barrel, !creative}});
            require(count_items(state, items::shulker_box) == (creative ? 1u : 2u) && !count_items(state, items::diamond),
                    "only a filled box returns in creative");
            std::vector<ItemStack> contents(27);
            contents.back() = {items::diamond, 3};
            require(dropped(state, items::shulker_box).components == data.game->with_container(patch, contents).value(),
                    "shulker_boxes, the name and the last slot stay with the item");
            require(count_items(state, items::apple) == 4 && count_items(state, items::barrel) == (creative ? 0u : 1u),
                    "loose contents appear once");
            if (!creative) require(dropped(state, items::barrel).components == patch, "barrel copies the name alone");
        }
    });
    pack.files["data/minecraft/loot_table/blocks/barrel.json"] = R"({"type":"minecraft:block","pools":[{"rolls":1,
        "entries":[{"type":"minecraft:item","name":"minecraft:stick","functions":[{"function":"minecraft:copy_components",
        "source":"block_entity","exclude":["minecraft:custom_name"]}]}]}]})";
    pack.files["data/minecraft/loot_table/blocks/white_banner.json"] = pack.files.at("data/minecraft/loot_table/blocks/barrel.json");
    pack.save();
    releases(pack, [&](const VersionBundle& b, const server::ServerData& data) {
        Scene scene(b, data.game);
        auto state = scene.step({place(barrel, blocks::barrel(Direction::up)), place(other, blocks::barrel(Direction::up))});
        for (auto& [pos, be] : state.level(DimensionId::overworld).block_entities)
            if (pos == barrel) be.components = named(items::barrel, 1, "Store", 0, b.protocol).components;
        scene.open(state);
        state = scene.step({PlayerBreak{alex, barrel, true}});
        require(dropped(state, items::stick) == ItemStack{items::stick, 1}, "the replacement excludes the name");
        using Mode = LootGrant::Mode;
        const std::vector<std::string> names{"minecraft:blocks/barrel"};
        state = scene.step({LootGrant{alex, names, Mode::give, {alex}}, LootGrant{alex, names, Mode::spawn, {}, {3, 32, 12}},
                            LootGrant{alex, names, Mode::insert, {}, {10, 32, 2}}});
        require(count_items(state, items::stick) == 3 && block_entity_at(state, other)->slots[0].item == items::stick &&
                std::ranges::count(state.players.front().slots, ItemStack{items::stick, 1}) == 1,
                "give, spawn and insert use the same replacement with no source block");
        const auto banner = [&](std::string_view name) {
            const auto id = registry::find_block(b.schema.content_release, name).value();
            return BlockState::registered(registry::block(id).default_state);
        };
        scene.step({place(box.relative(Direction::down), blocks::stone()), place(barrel.relative(Direction::south), blocks::stone()),
                    place(box, banner("white_banner")), place(barrel, banner("white_wall_banner"))});
        state = scene.step({PlayerBreak{alex, box, true}, PlayerBreak{alex, barrel, true}});
        require(count_items(state, items::stick) == 5 && !count_items(state, items::white_banner),
                "a wall banner uses the standing banner's pack program");
    });
}

// The same selectors, in the same order, with and without the tables.
// The standalone pools have independent recordings in the rules and
// simulation suites. Compare launches, gear, experience and cursors too.
WorldDump kill_group(const VersionBundle& b, std::shared_ptr<const GameData> game,
                     std::initializer_list<EntityKind> kinds, bool burning = false) {
    Scene scene(b, game);
    auto state = scene.step({SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"doMobLoot", 1}});
    StoredPlacement kill{};
    kill.return_only = true;
    for (const auto kind : kinds) {
        auto& e = species::put(state, kind, {2.5 + kill.actors.size() * 2, 32., 2.5}, 4411, true);
        if (burning && animal_species(kind)) e.animal().timers.arrow_fire = 60;
        if (burning && e.fish_family()) e.fish().fire = 60;
        kill.actors.push_back({e.id, e.uuid.high, e.uuid.low, DimensionId::overworld});
    }
    scene.open(state);
    auto result = scene.step({kill});
    require(of_kind(scene.strict->trace(), TraceKind::command_kill).size() == kinds.size(), "all selected deaths ran");
    return result;
}

CIRCUIT_TEST("event loot shares pending pack rolls with standalone animal and monster pools") {
    DensityPack pack;
    const std::string root = "data/minecraft/loot_table/entities/";
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")},
        {root + "cow.json", R"({"random_sequence":"minecraft:entities/pig","pools":[{"rolls":1,"entries":[
            {"type":"item","name":"diamond","functions":[{"function":"set_count","count":{"min":1,"max":8}}]}]}]})"},
        {root + "skeleton.json", R"({"random_sequence":"minecraft:entities/zombie","pools":[{"rolls":1,"entries":[
            {"type":"item","name":"apple","functions":[{"function":"set_count","count":{"min":1,"max":8}}]}]}]})"}};
    pack.save();
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto data = server::load_server_data(b, {{}, {pack.root}}).value();
        using enum EntityKind;
        const auto result = kill_group(b, data.game, {cow, pig, cow, zombie, skeleton, zombie});
        const auto& streams = result.overworld().sequences;
        const auto& beef = *data.game->reward_tables.at("minecraft:entities/cow");
        auto pigs = RandomSequence::create(seed, beef.sequence_hash(), {});
        unsigned diamonds = 1 + pigs.next_int(8);
        const unsigned pork = 1 + pigs.next_int(3);
        diamonds += 1 + pigs.next_int(8);
        require(count_items(result, items::diamond) == diamonds && count_items(result, items::porkchop) == pork &&
                std::ranges::find(streams, std::pair{beef.sequence(), pigs}) != streams.end(), "cow, pig, cow");
        const auto& bones = *data.game->reward_tables.at("minecraft:entities/skeleton");
        auto zombies = RandomSequence::create(seed, bones.sequence_hash(), {});
        unsigned flesh = zombies.next_int(3);
        const unsigned apples = 1 + zombies.next_int(8);
        flesh += zombies.next_int(3);
        require(count_items(result, items::rotten_flesh) == flesh && count_items(result, items::apple) == apples &&
                streams.size() == 2 && std::ranges::find(streams, std::pair{bones.sequence(), zombies}) != streams.end(),
                "zombie, skeleton, zombie");
    }
}

CIRCUIT_TEST("event loot awards no experience for a credited kitten with a loaded cat table") {
    DensityPack pack;
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")}};
    pack.save();
    releases(pack, [](const VersionBundle& b, const server::ServerData& data) {
        const auto kill = [&](std::shared_ptr<const GameData> game) {
            Scene scene(b, game);
            auto state = scene.step({SetGameRule{"doMobLoot", 1}});
            auto& cat = species::put(state, EntityKind::cat, {2.5, 32., 2.5}, 4411, true);
            cat.mob().edit_cat().profile.age = -100;
            cat.mob().player_credit = 20;
            StoredPlacement order{};
            order.return_only = true;
            order.actors.push_back({cat.id, cat.uuid.high, cat.uuid.low, DimensionId::overworld});
            scene.open(state);
            auto result = scene.step({order});
            require(of_kind(scene.strict->trace(), TraceKind::command_kill).size() == 1, "kitten killed");
            return result;
        };
        const auto loaded = kill(data.game);
        const auto standalone = kill({});
        require(loaded.overworld().entities == standalone.overworld().entities && loaded.overworld().entities.size() == 1 &&
                loaded.overworld().sequences.empty(), "no orbs, stacks or cat sequence");
    });
}

CIRCUIT_TEST("event loot keeps the recorded creature pools and follows nested and shared pack tables") {
    DensityPack pack;
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")}};
    pack.save();
    releases(pack, [](const VersionBundle& b, const server::ServerData& data) {
        using enum EntityKind;
        const auto check = [&](std::initializer_list<EntityKind> kinds, bool burning = false) {
            const auto loaded = kill_group(b, data.game, kinds, burning);
            const auto standalone = kill_group(b, {}, kinds, burning);
            require(loaded.overworld().sequences == standalone.overworld().sequences,
                    std::format("{} sequence after {}", b.id, entity_kind_name(*kinds.begin())));
            require(loaded.overworld().entities == standalone.overworld().entities,
                    std::format("{} ordered drops after {}", b.id, entity_kind_name(*kinds.begin())));
        };
        for (bool burning : {false, true}) {
            check({cow, chicken, pig, sheep, cow}, burning);
            check({cod, salmon, tropical_fish, pufferfish}, burning);
        }
        check({zombie, drowned, skeleton, spider, creeper, witch, zombie});
        check({blaze, ghast, wither_skeleton, breeze, iron_golem});
    });

    const std::string root = "data/minecraft/loot_table/entities/";
    for (const auto* kind : {"cow", "zombie"})
        pack.files[root + kind + ".json"] = R"({"random_sequence":"lab:shared","pools":[{"rolls":1,"entries":[
            {"type":"item","name":"diamond","functions":[{"function":"set_count","count":{"min":1,"max":8}}]}]}]})";
    pack.files[root + "sheep/white.json"] = R"({"pools":[{"rolls":1,"entries":[{"type":"item","name":"apple"}]}]})";
    pack.save();
    releases(pack, [](const VersionBundle& b, const server::ServerData& data) {
        const auto result = kill_group(b, data.game, {EntityKind::cow, EntityKind::zombie, EntityKind::cow, EntityKind::sheep});
        const auto& table = *data.game->reward_tables.at("minecraft:entities/cow");
        auto next = RandomSequence::create(seed, table.sequence_hash(), {});
        unsigned total = 0;
        for (int i = 0; i < 3; ++i) total += 1 + next.next_int(8);
        require(count_items(result, items::diamond) == total && count_items(result, items::apple) == 1 &&
                count_items(result, items::white_wool) == 0, "the parent sheep table uses the pack's white subtable");
        const auto& streams = result.overworld().sequences;
        require(streams.size() == 2 && std::ranges::find(streams, std::pair{table.sequence(), next}) != streams.end(),
                "one shared sequence across species, no speculative species draws");
    });
}

WorldDump shear(const VersionBundle& b, const std::shared_ptr<const GameData>& game, EntityKind kind) {
    Scene scene(b, game);
    auto state = scene.step({SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"doMobLoot", 0},
                             SetPlayerSlot{alex, 36, {items::shears, 1}}});
    auto& animal = species::put(state, kind, {8.5, 32., 6.5}, 4411, true);
    if (kind == EntityKind::sheep) {
        const auto& table = *game->reward_tables.at("minecraft:shearing/sheep");
        state.level(DimensionId::overworld).sequences.emplace_back(table.sequence(), RandomSequence::create(0, table.sequence_hash(), {}));
    }
    if (kind == EntityKind::bogged)
        state.level(DimensionId::overworld).sequences.emplace_back("minecraft:shearing/bogged",
            RandomSequence::create(0, {}, {114, false, false}));
    if (kind == EntityKind::mooshroom) wildlife::as<wildlife::Mooshroom>(animal.mob().edit_equipped().profile).brown = true;
    const PlayerUseAnimal use{alex, animal.id, 0, true};
    scene.open(state);
    auto after = scene.step({use});
    require(after.players.front().slots[36].damage == 1, std::format("one cut of {}", entity_kind_name(kind)));
    return after;
}

CIRCUIT_TEST("event loot shears through the parent sequence and the current variant subtable") {
    DensityPack pack;
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")}};
    pack.save();
    releases(pack, [](const VersionBundle& b, const server::ServerData& data) {
        using enum EntityKind;
        const auto fleece = shear(b, data.game, sheep);
        require(count_items(fleece, items::white_wool) == 2 && fleece.overworld().entities.size() == 3 &&
                fleece.overworld().sequences.size() == 1, "two separate drops at the first recorded cut");
        const auto fungi = shear(b, data.game, bogged);
        auto next = fungi.overworld().sequences.at(0).second;
        require(count_items(fungi, items::red_mushroom) == 1 && count_items(fungi, items::brown_mushroom) == 1 &&
                next.next_int(1000000) == 941680, "the two recorded bogged rolls");
        const auto brown = shear(b, data.game, mooshroom);
        require(count_items(brown, items::brown_mushroom) == 5 && brown.overworld().entities.size() == 6,
                "five mushrooms and the converted cow");
        require(count_items(shear(b, data.game, snow_golem), items::carved_pumpkin) == 1, "one pumpkin");
    });
    for (const auto* name : {"sheep/white", "mooshroom/brown", "bogged", "snow_golem"})
        pack.files[std::string("data/minecraft/loot_table/shearing/") + name + ".json"] =
            R"({"pools":[{"rolls":1,"entries":[{"type":"item","name":"emerald"}]}]})";
    pack.save();
    releases(pack, [](const VersionBundle& b, const server::ServerData& data) {
        for (auto kind : {EntityKind::sheep, EntityKind::mooshroom, EntityKind::bogged, EntityKind::snow_golem})
            require(count_items(shear(b, data.game, kind), items::emerald) == 1, "pack shearing replacement");
    });
}

CIRCUIT_TEST("event loot selects the hen's variant without changing the renewal or launch stream") {
    DensityPack pack;
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")}};
    for (bool custom : {false, true}) {
        if (custom)
            pack.files["data/minecraft/loot_table/gameplay/chicken_lay.json"] =
                R"({"random_sequence":"lab:hen","pools":[{"rolls":2,"entries":[{"type":"item","name":"apple"}]}]})";
        pack.save();
        releases(pack, [&](const VersionBundle& b, const server::ServerData& data) {
            for (auto variant : {AnimalVariant::temperate, AnimalVariant::cold, AnimalVariant::warm}) {
                if (b.protocol == 769 && variant != AnimalVariant::temperate) continue;
                Scene scene(b, data.game);
                auto state = scene.step({SetGameRule{"doMobLoot", 0}, SetGameRule{"doEntityDrops", 0}});
                auto& hen = species::put(state, EntityKind::chicken, {6.5, 32., 4.5}, 4411, true);
                hen.animal().variant = variant;
                hen.animal().timers.egg_lay_time = 1;
                Scene standalone(b, {});
                standalone.open(state);
                scene.open(state);
                const auto reference = standalone.step({});
                const auto laid = scene.step({});
                require(laid.overworld().entities.front() == reference.overworld().entities.front(), "same renewed timer");
                if (custom) {
                    require(count_items(laid, items::apple) == 2 && laid.overworld().entities.size() == 3 &&
                            laid.overworld().sequences.at(0).first == "lab:hen", "two pack rolls");
                } else {
                    require(laid.overworld().entities.size() == 2 && laid.overworld().entities == reference.overworld().entities,
                            "the official table preserves the entire launched egg");
                }
            }
        });
    }
}

CIRCUIT_TEST("event loot rolls piglin barter at expiry and a sniffer gift at seed release") {
    DensityPack pack;
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")}};
    for (const bool custom : {false, true}) {
        if (custom)
            for (const auto* name : {"piglin_bartering", "sniffer_digging"})
                pack.files[std::string("data/minecraft/loot_table/gameplay/") + name + ".json"] =
                    R"({"random_sequence":"lab:gift","pools":[{"rolls":1,"entries":[{"type":"item","name":"emerald"},
                        {"type":"item","name":"diamond"}]}]})";
        pack.save();
        releases(pack, [&](const VersionBundle& b, const server::ServerData& data) {
            for (const bool barter : {true, false}) {
                Scene scene(b, data.game);
                auto state = scene.step({SetDifficulty{2}, SetDayTime{18000}, SetGameRule{"doMobLoot", 0},
                    SetGameRule{"mobGriefing", 0}, place({4, 31, 6}, blocks::stone()), place({6, 31, 6}, registry_block("dirt"))});
                auto& actor = species::put(state, barter ? EntityKind::piglin : EntityKind::sniffer, {4.5, 32., 6.5});
                actor.on_ground = true;
                auto& gear = actor.mob().edit_equipped();
                if (barter) {
                    gear.profile.gear[1] = {items::gold_ingot, 1};
                    gear.profile.drop[1] = 2.f;
                    gear.admire = 1;
                } else {
                    auto& brain = wildlife::as<wildlife::Sniffer>(gear.profile);
                    brain.goal = {6, 31, 6};
                    brain.state = wildlife::Sniffer::digging;
                    brain.remaining = 50;
                    brain.drop_at = brain.release = 1;
                }
                const std::string key = custom ? "lab:gift" : barter ? "minecraft:gameplay/piglin_bartering" :
                                                                       "minecraft:gameplay/sniffer_digging";
                RandomSequence next{0, 4608};
                state.level(DimensionId::overworld).sequences.emplace_back(key, next);
                scene.open(state);
                const auto result = scene.step({});
                if (custom) {
                    const auto expected = next.next_int(2) ? items::diamond : items::emerald;
                    require(count_items(result, expected) == 1, "pack gift");
                } else if (barter) {
                    (void)next.next_int(b.protocol == 769 ? 459 : 469);
                    const auto expected = b.protocol == 769 ? ItemStack{items::string, static_cast<std::uint8_t>(3 + next.next_int(7))}
                                                            : ItemStack{items::dried_ghast, 1};
                    require(dropped(result, expected.item) == expected, "release-specific barter");
                } else {
                    const auto expected = next.next_int(2) ? items::pitcher_pod : items::torchflower_seeds;
                    require(count_items(result, expected) == 1, "sniffer gift");
                }
                const auto& streams = result.overworld().sequences;
                require(streams.size() == 1 && streams.front() == std::pair{key, next}, "one gift stream");
                if (barter) require(result.overworld().entities.front().mob().equipped().profile.gear[1].empty(), "ingot spent");
            }
        });
    }
}
} // namespace
} // namespace circuit::test
