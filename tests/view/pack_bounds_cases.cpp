// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/recipe_book.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/anvil_command_storage.hpp"
#include "live_world.hpp"
#include <circuit/storage/checkpoint.hpp>
#include <fstream>
#include <circuit/server/anvil.hpp>
#include <ranges>
#include <set>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/loot.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <circuit/gameplay/reward_loot.hpp>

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

CIRCUIT_TEST("enchantments with numbers outside their format refuse the pack and huge costs stay finite") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto load = [&](std::string_view level, std::string_view weight, std::string_view base) {
            Authored pack;
            pack.files["data/minecraft/enchantment/sharpness.json"] = R"({"description":"a","supported_items":"minecraft:diamond_sword","weight":)" +
                std::string(weight) + R"(,"max_level":)" + std::string(level) + R"(,"min_cost":{"base":)" + std::string(base) +
                R"(,"per_level_above_first":11},"max_cost":{"base":21,"per_level_above_first":11},"anvil_cost":1,"slots":["mainhand"]})";
            pack.save();
            return server::load_server_data(bundle, {jar, {pack.root}});
        };
        for (const auto& [level, weight] : {std::pair{"2147483647", "10"}, {"0", "10"}, {"1e300", "10"}, {"256", "10"}, {"5", "0"}, {"5", "-1"}}) {
            const auto data = load(level, weight, "1");
            require(!data && data.error().contains("sharpness"), std::string("max_level ") + level + " and weight " + weight + (data ? "" : ": " + data.error()));
        }
        require(load("255", "1024", "1").has_value(), "the bounds themselves");
        const auto data = load("5", "10", "1e300");
        require(data.has_value(), "a huge cost is no error");
        const auto costs = data->game->enchantment_min_cost | std::views::values | std::views::keys;
        require(std::ranges::max(costs) == 1 << 22 && std::ranges::min(costs) >= 0, "a huge cost stays huge");
    }
}

CIRCUIT_TEST("a reward table with text beyond an NBT string is left out") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        Authored pack;
        const auto chest = [](const std::string& data) {
            return R"({"type":"minecraft:chest","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:stone","functions":[)"
                   R"({"function":"minecraft:set_components","components":{"minecraft:custom_data":{"a":")" + data + R"("}}}]}]}]})";
        };
        pack.files["data/lab/loot_table/long.json"] = chest(std::string(70'000, 'x'));
        pack.files["data/lab/loot_table/short.json"] = chest("x");
        pack.save();
        const auto data = server::load_server_data(bundle, {{}, {pack.root}});
        require(data.has_value(), "the pack loads");
        require(data->game->reward_tables.contains("lab:short") && !data->game->reward_tables.contains("lab:long"), "only the short one");
    }
}

CIRCUIT_TEST("the recipe book shows no recipe that cannot be made") {
    for (auto version : releases) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        Authored pack;
        const auto recipe = [&](const std::string& name, const std::string& body) {
            pack.files["data/lab/recipe/" + name + ".json"] = "{" + body + "}";
        };
        const std::string key = R"("key":{"A":"minecraft:stone"},)", stone = R"("result":{"id":"minecraft:dirt"})";
        recipe("good", R"("type":"minecraft:crafting_shaped","pattern":["AAA","A  "],)" + key + stone);
        recipe("uneven", R"("type":"minecraft:crafting_shaped","pattern":["AAA","A"],)" + key + stone);
        recipe("wide", R"("type":"minecraft:crafting_shaped","pattern":["AAAAA"],)" + key + stone);
        recipe("count", R"("type":"minecraft:crafting_shapeless","ingredients":["minecraft:stone"],"result":{"id":"minecraft:dirt","count":256})");
        recipe("empty", R"("type":"minecraft:crafting_shapeless","ingredients":[],)" + stone);
        recipe("slow", R"("type":"minecraft:smelting","ingredient":"minecraft:stone","cookingtime":1e300,)" + stone);
        pack.save();
        const auto data = server::load_server_data(bundle, {{}, {pack.root}}).value();
        std::string names;
        for (const auto& [id, at] : data.recipe_book->by_id) names += id + " ";
        require(names == "lab:good ", "recipes in the book: " + names);
    }
}

CIRCUIT_TEST("an export that cannot write a value leaves nothing behind that stops the next one") {
    for (auto version : releases) {
        Host h(version, portal_rules);
        Directory dir;
        server::anvil::ExportOptions options;
        options.expected_entity_namespace = h.engine->dump().entity_namespace;
        options.level_name = std::string(70'000, 'x');
        const auto target = dir.path / "copy";
        const auto failed = server::anvil::export_world(h.engine->dump(), h.bundle, target, options);
        require(!failed, "a name beyond an NBT string");
        require(std::filesystem::is_empty(dir.path), "nothing is left");
        options.level_name = "Copy";
        const auto done = server::anvil::export_world(h.engine->dump(), h.bundle, target, options);
        require(done.has_value(), done ? "" : done.error());
    }
}

CIRCUIT_TEST("packs with endless tag chains or gigabytes of resources are refused") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    Authored chain;
    const auto name = [](int i) { return "t" + std::to_string(10'000 + i); };
    for (int i = 0; i < 2000; ++i)
        chain.files["data/lab/tags/item/" + name(i) + ".json"] =
            i == 1999 ? R"({"values":["minecraft:stone"]})" : R"({"values":["#lab:)" + name(i + 1) + R"("]})";
    chain.save();
    const auto deep = server::load_server_data(bundle, {{}, {chain.root}});
    require(!deep && deep.error().contains("nesting depth"), deep ? "accepted" : deep.error());
    Authored large;
    large.files["data/lab/loot_table/a.json"] = "{}";
    large.save();
    for (int i = 0; i < 17; ++i) {
        const auto file = large.root / ("data/lab/loot_table/b" + std::to_string(i) + ".json");
        std::ofstream(file).close();
        std::filesystem::resize_file(file, 16u << 20); // sparse
    }
    const auto full = server::load_server_data(bundle, {{}, {large.root}});
    require(!full && full.error().contains("resource budget"), full ? "accepted" : full.error());
}

CIRCUIT_TEST("a reward table whose conditions cost more than its rolls gives nothing") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    Authored pack;
    std::string terms;
    for (int i = 0; i < 1000; ++i) terms += std::string(i ? "," : "") + R"({"condition":"minecraft:killed_by_player"})";
    const auto table = [&](int rolls) {
        return R"({"type":"minecraft:chest","pools":[{"rolls":)" + std::to_string(rolls) +
            R"(,"entries":[{"type":"minecraft:item","name":"minecraft:stone","conditions":[{"condition":"minecraft:all_of","terms":[)" + terms + "]}]}]}]}";
    };
    pack.files["data/lab/loot_table/few.json"] = table(2);
    pack.files["data/lab/loot_table/many.json"] = table(4000);
    pack.save();
    const auto data = server::load_server_data(bundle, {{}, {pack.root}}).value();
    gameplay::RewardRandom rng{gameplay::LevelRandom(71)};
    require(data.game->reward_tables.at("lab:few")->roll(*data.game, rng, {.killed_by_player = true}).has_value(), "two rolls");
    require(!data.game->reward_tables.at("lab:many")->roll(*data.game, rng, {.killed_by_player = true}), "four million checks");
}

CIRCUIT_TEST("saved command storage may be empty and long namespaces are named in the error") {
    namespace storage = server::anvil::command_data;
    using protocol::nbt::Tag;
    Directory dir;
    auto root = Tag::compound(), data = Tag::compound(), contents = Tag::compound(), full = Tag::compound();
    full.set("a", Tag::int_(1));
    contents.set("empty", Tag::compound());
    contents.set("full", full);
    data.set("contents", contents);
    root.set("data", data);
    root.set("DataVersion", Tag::int_(4189));
    static Bytes file;
    protocol::Writer out;
    protocol::nbt::write_network(out, root);
    file = out.take();
    file.insert(file.begin() + 1, 2, std::byte{}); // the empty name of a file's root
    std::ofstream(dir.path / "command_storage_lab.dat").close();
    const auto loaded = storage::load(dir.path, 4189, [](const std::filesystem::path&) -> std::expected<Bytes, std::string> { return file; });
    require(loaded.has_value(), loaded ? "" : loaded.error());
    require(loaded->image().size() == 1 && loaded->image()[0].id == "lab:full", "only the entry with contents");
    gameplay::CommandStore store;
    require(store.apply({std::string(240, 'n') + ":x", loaded->image()[0].value}).has_value(), "a long namespace");
    const auto saved = storage::save(dir.path, 4189, gameplay::StorageSnapshot(store.image()),
                                     [](const std::filesystem::path&, std::span<const std::byte>) -> std::expected<void, std::string> { return {}; });
    require(!saved && saved.error().contains("namespace too long"), "the reason is named");
}

CIRCUIT_TEST("a chest with more than 256 viewers survives a checkpoint") {
    Live s("java-1.21.8", nullptr);
    s.turn({place({9, 0, 8}, blocks::chest())});
    storage::Checkpoint point{"java-1.21.8", std::string(portal_rules), 7, s.world->read_engine().dump(), {}};
    auto& cells = point.state.levels.at(0).block_entities;
    require(cells.size() == 1, "one chest");
    for (std::uint64_t i = 1; i <= 300; ++i) cells[0].second.viewers.push_back({i, i});
    const auto copy = storage::decode_checkpoint(storage::encode_checkpoint(point));
    require(copy.has_value(), copy ? "" : copy.error());
    require(copy->state == point.state, "all of them");
}

CIRCUIT_TEST("a long chain of recipes and advancements is followed to its end in order") {
    constexpr std::size_t length = 100'000;
    server::RecipeBook book;
    book.recipes.resize(length + 1);
    book.advancements.resize(length);
    book.by_recipe.resize(length + 1);
    for (std::size_t i = 0; i < length; ++i) {
        book.advancements[i].criteria.emplace_back();
        book.advancements[i].requirements = {{0}};
        book.advancements[i].rewards = {i + 1};
        book.by_recipe[i].push_back({i, 0});
    }
    server::PlayerBook player;
    const std::size_t first[]{0};
    const auto unlocks = server::award(book, player, first);
    require(unlocks.size() == length + 1 && player.done.size() == length && player.known.size() == length + 1, "every step");
    for (std::size_t i = 0; i < unlocks.size(); ++i) require(unlocks[i] == std::vector{i}, "in order");
}

CIRCUIT_TEST("enchantments with the largest costs of their format do not wrap around in an anvil or a grindstone") {
    for (auto version : releases) {
        const auto* jar = jar_of(version);
        if (!jar) continue;
        Authored pack;
        pack.files["data/minecraft/enchantment/sharpness.json"] =
            R"({"description":"a","supported_items":"minecraft:diamond_sword","weight":10,"max_level":255,)"
            R"("min_cost":{"base":4194304,"per_level_above_first":4194304},"max_cost":{"base":4194304,"per_level_above_first":4194304},)"
            R"("anvil_cost":2147483647,"slots":["mainhand"]})";
        pack.save();
        Live s(version, jar, &pack);
        const auto& game = *s.data->game;
        const auto rules = std::ranges::find_if(game.enchantment_rules, [](const auto& e) { return e.second.anvil_cost == INT32_MAX; });
        require(rules != game.enchantment_rules.end(), "the enchantment");
        const auto sword = [&](int level) {
            const std::vector<std::pair<std::uint32_t, std::int32_t>> levels{{rules->first, level}};
            return ItemStack{items::diamond_sword, 1, 0, game.with_enchantments({}, false, levels, false, 0).value()};
        };
        constexpr BlockPos at{9, 0, 8}, below{9, -1, 8};
        const auto move = [&](std::int16_t slot) { s.turn({ContainerClick{player, at, slot, 0, 1, true, {}, {}}}); };
        s.turn({place(below, blocks::stone()), place(at, registry_block("anvil")), SetPlayerSlot{player, 36, sword(1)}, SetPlayerSlot{player, 37, sword(1)}});
        move(30);
        move(31);
        const auto inventory = s.world->read_engine().player(player).value();
        require(inventory.anvil_cost == INT32_MAX, "the cost is the largest number, not " + std::to_string(inventory.anvil_cost));
        require(game.enchantments_of(inventory.anvil[2].components, false) == std::vector<std::pair<std::uint32_t, std::int32_t>>{{rules->first, 2}},
                "level 2 from two of level 1");
        s.turn({place(at, blocks::air())});
        s.turn({place(at, registry_block("grindstone")), SetPlayerSlot{player, 36, sword(255)}, SetPlayerSlot{player, 37, sword(255)}});
        move(30);
        move(31);
        move(2);
        std::int64_t points = 0;
        const auto state = s.world->read_engine().dump();
        for (const auto& e : state.levels.at(0).entities)
            if (e.kind == EntityKind::experience_orb) points += std::int64_t{e.orb().experience} * e.orb().orbs;
        require(points >= 1 << 21 && points <= 1 << 22, "experience: " + std::to_string(points));
    }
}
} // namespace
} // namespace circuit::test
