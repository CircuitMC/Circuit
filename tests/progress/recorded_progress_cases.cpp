// SPDX-License-Identifier: AGPL-3.0-only
#include "../view/advancement_trial.hpp"
#include "../anvil/saved_world.hpp"
#include "../support/density_pack.hpp"
#include "../../src/server/anvil_knowledge.hpp"
#include "../../src/server/anvil_statistics.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {
namespace files = server::anvil::players;

std::string text_file(const std::filesystem::path& file) {
    std::ifstream in(file);
    require(in.good(), file.string());
    return {std::istreambuf_iterator<char>(in), {}};
}

// Use each player's three matching files. Check the original dates and
// completion flags during exchange, then compare live awards by name.
PlayerInventory recorded(const VersionBundle& bundle, const server::ServerData& data, const std::string& uuid) {
    const auto world = saved_world::directory(bundle.game_version);
    const auto saved = saved_world::load(world / "playerdata" / (uuid + ".dat"));
    const auto progress = text_file(world / "advancements" / (uuid + ".json"));
    const auto stats = text_file(world / "stats" / (uuid + ".json"));
    const server::anvil::PlayerFiles options{data.recipe_book.get(), data.game.get()};
    PlayerInventory inv, copy;
    const auto read = files::read_progress(inv, saved.find("recipeBook"), progress, bundle, options);
    require(read.has_value(), read ? "" : read.error());
    inv.statistics = files::read_statistics(stats, bundle).value();
    const auto exported = files::write_progress(inv, bundle, options).value();
    require(files::read_progress(copy, &exported.recipes, exported.advancements, bundle, options).has_value() &&
            copy.knowledge == inv.knowledge && copy.known_crafting == inv.known_crafting, "progress round trip");
    require(files::read_statistics(files::write_statistics(inv.statistics, bundle).value(), bundle) == inv.statistics,
            "statistics round trip");
    return inv;
}

void same_progress(const PlayerInventory& actual, const PlayerInventory& expected) {
    const auto& a = actual.knowledge.data();
    const auto& b = expected.knowledge.data();
    for (const auto& [id, criteria] : b.advancements) {
        const auto found = a.advancements.find(id);
        require(found != a.advancements.end() && found->second.size() == criteria.size(), id);
        for (const auto& [key, _] : criteria) require(found->second.contains(key), id + "/" + key);
    }
    require(a.advancements.size() == b.advancements.size(), "no additional advancements");
    for (const auto& [name, highlighted] : b.recipes)
        require(a.recipes.contains(name) && a.recipes.at(name) == highlighted, name);
    require(a.recipes.size() == b.recipes.size() && actual.known_crafting == expected.known_crafting,
            "same recipe book and limited crafting choices");
}

bool announced(Host& h, std::string_view title) {
    const auto needle = std::as_bytes(std::span(title));
    const auto chat = h.selected({h.packet("system_chat")});
    return std::ranges::any_of(chat, [&](const auto& frame) { return !std::ranges::search(frame, needle).empty(); });
}

// Read the newly visible root while chat is disabled. Its toast flag
// comes from the definition in this version's pack.
void check_root(Host& h, const server::ServerData& data) {
    auto offset = h.read;
    const auto packets = h.selected(h.id, offset, {h.packet("update_advancements")});
    const auto& book = *data.recipe_book;
    const auto& root = book.advancements.at(book.advancement_ids.at("minecraft:story/root"));
    const auto& display = root.display.value();
    for (const auto& packet : packets) {
        auto in = protocol::open_packet(packet).value().fields;
        (void)in.boolean().value();
        if (in.varint().value() == 0 || in.string().value() != root.id) continue;
        require(!in.boolean().value() && in.boolean().value(), "displayed root without a parent");
        (void)protocol::nbt::read_network(in).value();
        (void)protocol::nbt::read_network(in).value();
        require(in.varint() == display.icon.count && in.varint() == h.item(display.icon.item), "root icon");
        (void)h.wire.components().read(in, data.components).value();
        require(in.varint() == display.frame && bool(in.i32().value() & 2) == display.toast, "frame and toast");
        return;
    }
    require(false, "missing story root");
}

CIRCUIT_TEST("a recipe reward chain pays once through repeated events and pack removal") {
    DensityPack pack;
    std::erase_if(pack.files, [](const auto& file) { return file.first != "pack.mcmeta"; });
    pack.files["data/lab/recipe/gift.json"] = R"({"type":"minecraft:crafting_shapeless",
        "ingredients":["minecraft:dirt"],"result":{"id":"minecraft:stick"}})";
    pack.files["data/lab/advancement/start.json"] = R"({"criteria":{
        "joined":{"trigger":"minecraft:tick"},
        "stone":{"trigger":"minecraft:inventory_changed","conditions":{"items":[{"items":"minecraft:stone"}]}}},
        "rewards":{"experience":5,"recipes":["lab:gift"],"loot":["lab:fruit"],"function":"lab:mark"}})";
    pack.files["data/lab/advancement/learned.json"] = R"({"criteria":{
        "recipe":{"trigger":"minecraft:recipe_unlocked","conditions":{"recipe":"lab:gift"}}},
        "rewards":{"experience":2}})";
    pack.files["data/lab/loot_table/fruit.json"] = R"({"pools":[{"rolls":1,
        "entries":[{"type":"minecraft:item","name":"minecraft:apple"}]}]})";
    pack.files["data/lab/function/mark.mcfunction"] = "setblock 2 0 2 stone\n";
    pack.save();
    const Probes empty({});
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto load = [&](const auto& root) {
            return std::make_shared<server::ServerData>(server::load_server_data(bundle, {{}, {root}}).value());
        };
        const auto data = load(pack.root);
        Host h(version, portal_rules, nullptr, 0, false, data);
        h.join();
        for (int i = 0; i < 4; ++i) h.tick();
        const auto before = h.engine->player(player).value();
        require(before.knowledge.data().advancements.at("lab:start").size() == 1 &&
                before.knowledge.data().recipes.empty() && !before.xp_total, "partial progress pays nothing");
        h.selected({});
        h.tick({SetPlayerSlot{player, hotbar_first, {items::stone, 1}}});
        for (int i = 0; i < 3; ++i) h.tick();
        const auto earned = h.engine->player(player).value();
        const auto& journal = earned.knowledge.data();
        constexpr BlockPos mark{2, 0, 2};
        require(journal.advancements.at("lab:start").size() == 2 && journal.advancements.at("lab:learned").contains("recipe") &&
                journal.recipes.at("lab:gift") && h.selected({h.packet("recipe_book_add")}).size() == 1 &&
                h.engine->block(level, mark)->is(BlockType::stone), "one recipe, its criterion and the function");
        const auto paid_once = [&](Host& host) {
            const auto inv = host.engine->player(player).value();
            int apples{};
            for (const auto& stack : inv.slots) if (stack.item == items::apple) apples += stack.count;
            require(inv.xp_total == 7 && apples == 1 && inv.knowledge == earned.knowledge &&
                    host.engine->block(level, mark)->is_air(), "no second reward or change of date");
        };
        h.tick({place(mark, blocks::air()), SetPlayerSlot{player, hotbar_first, {items::stone, 2}}});
        for (int i = 0; i < 3; ++i) h.tick();
        paid_once(h);
        auto state = h.engine->dump();
        for (const auto& active : {load(empty.root), data}) {
            Host next(version, portal_rules, &state, 0, false, active);
            next.join();
            for (int i = 0; i < 4; ++i) next.tick();
            paid_once(next);
            state = next.engine->dump();
        }
    }
}

CIRCUIT_TEST("all statistic categories and custom ids survive Anvil, checkpoint and award_stats") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto& tables = *protocol::ContentTables::for_protocol(bundle.protocol);
        const auto ids = statistic_names(bundle.protocol);
        Statistics stats;
        std::map<std::pair<int, int>, int> expected;
        const auto add = [&](int kind, std::string_view name, int id) {
            const auto value = static_cast<int>(expected.size()) * 100;
            require(stats.set(bundle.protocol, static_cast<StatisticKind>(kind), name, value) &&
                    expected.emplace(std::pair{kind, id}, value).second, name);
        };
        add(0, "minecraft:stone", tables.block_id("minecraft:stone").value());
        for (int i = 1; i <= 5; ++i) add(i, "minecraft:iron_pickaxe", tables.item_id("minecraft:iron_pickaxe").value());
        for (int i = 6; i <= 7; ++i) add(i, "minecraft:pig", tables.entity_type("minecraft:pig").value());
        for (std::size_t i = 0; i < ids.custom.size(); ++i) add(8, ids.custom[i], static_cast<int>(i));

        Host h(version, portal_rules);
        auto state = h.engine->dump();
        auto& saved = state.players.emplace_back();
        saved.player = player;
        saved.statistics = files::read_statistics(files::write_statistics(stats, bundle).value(), bundle).value();
        const auto bytes = storage::encode_checkpoint({version, std::string(portal_rules), 7, state, {}});
        const auto restored = storage::decode_checkpoint(bytes).value();
        require(restored.state.players.at(0).statistics == stats, "statistics restored by name");
        const auto packet = h.wire.statistics(restored.state.players.at(0).statistics);
        auto message = protocol::open_packet(packet).value();
        auto& in = message.fields;
        require(message.id == h.packet("award_stats") && in.varint() == static_cast<int>(expected.size()), "statistics header");
        while (!expected.empty()) {
            const auto kind = in.varint().value();
            const auto id = in.varint().value();
            const auto entry = expected.find({kind, id});
            require(entry != expected.end() && in.varint() == entry->second, "unique category, registry index and count");
            expected.erase(entry);
        }
        require(!in.remaining(), "all statistic fields accounted for");
    }
}

// Inventory size, water, highlights and learning a removed recipe by
// crafting it, from compatibility/cases/client/recipes.json.
CIRCUIT_TEST("the live recipe book follows occupied slots, water, seeing and crafting a removed recipe") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        const auto& book = *data->recipe_book;
        auto host = full_host(version, data);
        auto& h = *host;
        const auto saved = [&] { return h.engine->player(player)->knowledge; };
        const auto additions = [&] { return h.selected({h.packet("recipe_book_add")}); };
        h.join();
        for (int i = 0; i < 3; ++i) h.tick();
        std::vector<CommandBody> nine;
        for (std::uint8_t i = 9; i < 18; ++i) nine.push_back(SetPlayerSlot{player, i, {items::dirt, 1}});
        h.tick(std::move(nine));
        h.tick();
        require(!saved().data().recipes.contains("minecraft:chest"), "nine occupied slots");
        additions();
        h.tick({SetPlayerSlot{player, 18, {items::dirt, 1}}});
        h.tick();
        require(saved().data().recipes.at("minecraft:chest") && additions().size() == 1, "tenth occupied slot");
        h.input(h.play("recipe_book_seen_recipe").varint(static_cast<int>(book.by_id.at("minecraft:chest"))).take());
        h.tick();
        require(!saved().data().recipes.at("minecraft:chest"), "acknowledged chest recipe");
        const auto dry = saved();
        h.tick({place({0, 0, 0}, blocks::water_source())});
        h.tick();
        const auto wet = saved();
        require(!book.in_water.empty() && additions().size() == book.in_water.size(), "water unlock packets");
        for (const auto& [index, criterion] : book.in_water) {
            const auto& entry = book.advancements.at(index);
            require(!dry.data().advancements.contains(entry.id) &&
                    wet.data().advancements.at(entry.id).contains(entry.criteria.at(criterion).name), entry.id);
            for (const auto recipe : entry.rewards) require(wet.data().recipes.at(book.recipes.at(recipe).id), entry.id);
        }
        h.tick();
        require(additions().empty() && saved() == wet, "staying in the water grants nothing twice");
        h.tick({SetPlayerSlot{player, hotbar_first, {items::oak_log, 1}}});
        h.tick({SetPlayerSlot{player, hotbar_first, {}}, SetPlayerSlot{player, 1, {items::oak_log, 1}}});
        require(saved().data().recipes.contains("minecraft:oak_planks"), "log moved from inventory to grid");
        h.command("recipe take @s oak_planks");
        h.tick();
        require(!saved().data().recipes.contains("minecraft:oak_planks"), "recipe taken away");
        h.tick({ContainerClick{player, {}, 0, 0, 1, false, {}, {}}});
        h.tick();
        require(saved().data().recipes.at("minecraft:oak_planks") && !saved().data().recipes.at("minecraft:chest"),
                "crafting restores the removed recipe and leaves the seen recipe alone");
    }
}

CIRCUIT_TEST("recorded advancement and recipe progress survives death, relog and restart") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        const auto data = std::make_shared<server::ServerData>(server::load_server_data(bundle, {jar, {}}).value());
        const auto first = recorded(bundle, *data, "404198aa-cc64-3021-9fdf-8766c0d0096c");
        const auto equipped = recorded(bundle, *data, "83450b92-796c-35b3-8382-f4e4e7dac4dd");
        auto host = full_host(version, data);
        auto& h = *host;
        h.join();
        h.tick({SetGameRule{"doImmediateRespawn", 0}, SetGameRule{"announceAdvancements", 0}});
        for (int i = 0; i < 22; ++i) h.tick();
        same_progress(h.engine->player(player).value(), first);
        h.selected({});
        h.tick({SetPlayerSlot{player, hotbar_first, {items::by_name("minecraft:crafting_table").value(), 1}}});
        h.tick();
        check_root(h, *data);
        require(!announced(h, "advancements.story.root.title"), "the game rule suppresses the announcement");
        h.tick({SetGameRule{"announceAdvancements", 1}});
        h.command("recipe give @s stick");
        h.tick({SetPlayerSlot{player, 5, {items::iron_helmet, 1}}, SetPlayerSlot{player, 9, {items::stone, 1}}});
        h.tick();
        require(announced(h, "advancements.story.obtain_armor.title"), "the armor is announced");
        const auto earned = h.engine->player(player).value();
        same_progress(earned, equipped);
        const auto preserved = [&] {
            const auto inv = h.engine->player(player);
            require(inv && inv->knowledge == earned.knowledge && inv->known_crafting == earned.known_crafting,
                    "no lost or retimed criteria, recipes or highlights");
        };
        h.command("kill @s");
        for (int i = 0; i < 3; ++i) h.tick();
        require(h.engine->player(player)->avatar->living.dead, "died");
        preserved();
        h.input(h.play("client_command").varint(0).take());
        for (int i = 0; i < 3; ++i) h.tick();
        require(!h.engine->player(player)->avatar->living.dead, "respawned");
        preserved();
        h.network.leave(h.id);
        for (int i = 0; i < 4; ++i) h.tick();
        h.join();
        for (int i = 0; i < 3; ++i) h.tick();
        preserved();
        const storage::Checkpoint point{version, std::string(portal_rules), 7, h.engine->dump(), {}};
        const auto saved = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        require(saved == point, "all player data survives the checkpoint");
        Host next(version, portal_rules, &saved.state, 0, false, data);
        next.join();
        for (int i = 0; i < 3; ++i) next.tick();
        const auto resumed = next.engine->player(player).value();
        require(resumed.knowledge == earned.knowledge && resumed.known_crafting == earned.known_crafting &&
                resumed.statistics.get(StatisticKind::custom, "minecraft:deaths") == 1, "restart after death");
        const auto& book = *data->recipe_book;
        const auto state = server::restore_book(book, earned.knowledge);
        std::set<std::size_t> visible;
        const auto reset = server::advancement_changes(book, state, visible, true);
        const auto expected = next.wire.update_advancements(book, state, reset, [&](auto id) { return next.item(id); });
        auto offset = next.read;
        require(next.selected(next.id, offset, {next.packet("update_advancements")}) == std::vector<Bytes>{expected},
                "one reset with the saved tree, progress and dates");
        require(!announced(next, "advancements.story.obtain_armor.title"), "restoration is silent");
    }
}
} // namespace
} // namespace circuit::test::avatar
