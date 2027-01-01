// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../../src/server/pack_reload.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>

namespace {
using namespace circuit;
using namespace circuit::contracts;
using test::require;
namespace fs = std::filesystem;

struct Packs {
    fs::path root;
    Packs() {
        auto path = (fs::temp_directory_path() / "circuit-reload-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary packs");
        root = path;
        for (const auto name : {"base", "more"})
            write(std::string(name) + "/pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"x"}})");
    }
    ~Packs() {
        std::error_code error;
        fs::remove_all(root, error);
    }
    void write(const std::string& file, std::string_view text) const {
        fs::create_directories((root / file).parent_path());
        std::ofstream out(root / file);
        out << text;
        out.close();
        require(out.good(), file);
    }
    app::Config config(const char* version) const {
        auto config = app::parse_config("floor-y=0\nseed=41\ngame-rule.spawnChunkRadius=0\nlog-sync-ticks=1\nplayer-rules=v15\n"
                                        "entity-namespace=6514614b-38ea-4024-b27d-e4754881f540\n");
        config.version = version;
        config.world = root / "world";
        config.packs.packs = {root / "base", root / "more"};
        return config;
    }
};

CIRCUIT_TEST("pack reload checkpoints the selection, preserves schedules and replays the new functions") {
    using app::World;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        const auto config = files.config(version);
        files.write("base/data/t/function/later.mcfunction", "time set 123");
        files.write("more/data/t/function/later.mcfunction", "time set 456");
        files.write("base/data/t/function/start.mcfunction", "data modify storage t:test n set value 1");
        files.write("base/data/minecraft/tags/function/load.json", R"({"values":["t:start"]})");
        gameplay::WorldDump live;
        std::string fingerprint;
        {
            World world(config, World::Open::play);
            const server::PackList base{"file/base"};
            const auto reload = [&] { return world.reload(base, world.next_ticket()); };
            require(!reload(), "the startup group cannot cross a reload");
            world.advance();
            auto tag = protocol::nbt::Tag::compound();
            tag.set("before", protocol::nbt::Tag::int_(17));
            protocol::Writer bytes;
            protocol::nbt::write_network(bytes, tag);
            const CommandStorage original{"t:prior", StorageValue::read(bytes.bytes()).value()};
            world.commands().admit(original).value();
            StoredPlacement order;
            order.return_only = true;
            order.operation = ScheduleFunction{"t:later", false, 5, false};
            world.commands().admit(std::move(order)).value();
            world.advance();
            const auto old = world.loaded_data();
            const auto before = world.engine().dump();
            require(!world.reload({"file/../base"}, world.next_ticket()) &&
                    !world.reload({"file/base", "file/base"}, world.next_ticket()), "only distinct configured names");
            // Broken recipes, loot tables, modifiers and predicates are left out instead (the cases below).
            for (const auto& name : {"tags/enchantment"}) {
                const auto path = std::string("base/data/t/") + name + "/bad.json";
                files.write(path, "{");
                require(!reload(), name);
                fs::remove(files.root / path);
            }
            files.write("base/data/t/function/later.mcfunction", "perf start");
            require(!reload() && world.loaded_data() == old && world.engine().dump() == before, "an invalid program changes nothing");
            files.write("base/data/t/function/later.mcfunction", "time set 789");
            files.write("base/data/t/tags/block/ignored.json", "{");
            require(!world.reload(base, world.next_ticket(), [](auto) -> storage::Status { return std::unexpected("cannot present"); })
                    && world.loaded_data() == old && world.engine().dump() == before, "client preflight also precedes commit");
            // A save that still runs belongs to the old data in every part.
            world.request_save(world.next_ticket(), {true, true, true});
            const auto ok = world.reload(base, world.next_ticket(), [&](auto) -> storage::Status {
                require(world.poll_save(), "no save runs while the data changes");
                return {};
            });
            require(ok.has_value(), ok ? "" : ok.error());
            for (const auto& file : fs::directory_iterator(config.world))
                require(!file.path().filename().string().starts_with("unreadable-"), "every generation met its own data");
            fingerprint = world.loaded_data()->fingerprint();
            require(!world.loaded_data()->packs->tag("block", "t:ignored") && !world.loaded_data()->packs->notes().empty(),
                    "malformed fixed tags are skipped with a note");
            const auto changed = world.engine().dump();
            require(fingerprint != old->fingerprint() && changed.time == before.time && changed.schedule.entries().size() == 2 &&
                    changed.schedule.count("t:later", false) == 1, "both the old schedule and the load tag");
            world.advance();
            const auto after = world.engine().dump();
            require(!after.command_storage.empty() && after.schedule.entries().size() == 1, "ran the load tag");
            require(after.command_storage.image().size() == 2 && std::ranges::contains(after.command_storage.image(), original),
                    "the load function added its value and retained the existing storage");
            for (int n = 0; n < 6; ++n) world.advance();
            live = world.engine().dump();
            require(live.schedule.empty() && live.day_time >= 789 && live.day_time < 796 &&
                    live.command_storage == after.command_storage, "the new body ran on the original schedule");
        }
        World reopened(config, World::Open::existing);
        require(reopened.loaded_data()->fingerprint() == fingerprint && reopened.engine().dump() == live,
                "the new log replays from its own data and load entry");
    }
}

// Recorded on 1.21.4. Apply the same reload rule on 1.21.8 pending a recording.
CIRCUIT_TEST("broken recipe overrides stay absent across pack reload and restart") {
    constexpr auto recipe = R"({"type":"minecraft:crafting_shapeless","ingredients":["minecraft:dirt"],"result":{"id":"minecraft:apple"}})";
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        const auto config = files.config(version);
        files.write("base/data/t/recipe/gift.json", recipe);
        files.write("more/data/t/recipe/other.json", recipe);
        const auto check = [](const server::ServerData& data) {
            require(data.game->crafting.size() == 1 && data.game->crafting.front().id == "t:other" &&
                    !data.recipe_book->by_id.contains("t:gift") && data.recipe_book->by_id.contains("t:other") &&
                    !data.packs->resources("recipe")->contains("t:gift"), "only the working recipe is visible");
            require(data.packs->notes() == std::vector<std::string>{"Skipping file/more (data/t/recipe/gift.json): no ingredients"},
                    "the broken override names its source and reason");
        };
        std::string installed;
        {
            app::World world(config, app::World::Open::play);
            world.advance();
            require(world.loaded_data()->recipe_book->by_id.contains("t:gift"), "the lower recipe starts active");
            files.write("more/data/t/recipe/gift.json", R"({"type":"minecraft:crafting_shapeless"})");
            const auto status = world.reload(server::pack_names(config.packs), world.next_ticket());
            require(status.has_value(), status ? "" : status.error());
            check(*world.loaded_data());
            installed = world.loaded_data()->fingerprint();
            world.advance();
        }
        app::World reopened(config, app::World::Open::existing);
        require(reopened.loaded_data()->fingerprint() == installed, "reopen the same stack");
        check(*reopened.loaded_data());
    }
}

// The reload observation is from 1.21.4. Use the same rule for 1.21.8 until recorded.
CIRCUIT_TEST("broken reward overrides mask lower files at startup and on pack reload") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        const auto config = files.config(version);
        const std::map<std::string, std::string> good{
            {"predicate", R"({"condition":"minecraft:random_chance","chance":1})"},
            {"item_modifier", R"({"function":"minecraft:set_count","count":2})"},
            {"loot_table", R"({"pools":[{"rolls":1,"entries":[{"type":"item","name":"apple"}]}]})"}};
        for (const auto& [kind, text] : good) {
            files.write("base/data/t/" + kind + "/gift.json", text);
            files.write("more/data/t/" + kind + "/other.json", text);
        }
        const auto active = app::load_world_data(config);
        for (const auto& [kind, text] : good) {
            require(active->packs->resources(kind)->contains("t:gift"), "lower file available");
            files.write("more/data/t/" + kind + "/gift.json", "{");
        }
        const auto check = [&](const server::ServerData& data) {
            for (const auto& [kind, text] : good) {
                const auto& resources = *data.packs->resources(kind);
                require(resources.size() == 1 && resources.at("t:other") == text, kind);
                const auto prefix = "Skipping file/more (data/t/" + kind + "/gift.json): ";
                require(std::ranges::count_if(data.packs->notes(), [&](const std::string& note) {
                    return note.starts_with(prefix) && note.size() > prefix.size();
                }) == 1, "one diagnostic for " + kind);
            }
            require(data.game->reward_tables.size() == 1 && data.game->reward_tables.contains("t:other") &&
                    data.game->item_modifiers.size() == 1 && data.game->item_modifiers.contains("t:other"),
                    "no stale programs");
        };
        check(*app::load_world_data(config));
        const auto broken = server::reload_data(config.bundle(), config.packs, *active).value();
        check(*broken);
        files.write("more/data/t/loot_table/gift.json", R"({"pools":[{"rolls":1}]})");
        files.write("more/data/t/predicate/gift.json", R"([{"condition":"random_chance"}])");
        files.write("more/data/t/item_modifier/gift.json", R"([{"function":"set_lore","lore":["A"]}])");
        check(*server::reload_data(config.bundle(), config.packs, *broken).value());
        for (const auto& [kind, text] : good) files.write("more/data/t/" + kind + "/gift.json", text);
        const auto fixed = server::reload_data(config.bundle(), config.packs, *broken).value();
        require(fixed->game->reward_tables.contains("t:gift") && fixed->game->item_modifiers.contains("t:gift") &&
                fixed->packs->resources("predicate")->contains("t:gift") && fixed->packs->notes().empty(), "repair");
    }
}

CIRCUIT_TEST("a malformed advancement replacement masks the lower definition on 1.21.4") {
    const Packs files;
    const auto config = files.config("java-1.21.4");
    constexpr auto lower = R"({"criteria":{"a":{"trigger":"minecraft:impossible"}}})";
    constexpr auto upper = R"({"criteria":{"a":{"trigger":"minecraft:impossible"},"b_two":{"trigger":"minecraft:impossible"}}})";
    constexpr auto path = "more/data/t/advancement/value.json";
    files.write("base/data/t/advancement/value.json", lower);
    files.write("more/data/t/advancement/other.json", lower);
    files.write(path, upper);
    const auto active = app::load_world_data(config);
    const auto& original = *active->recipe_book;
    require(original.advancements.at(original.advancement_ids.at("t:value")).criteria.size() == 2, "upper definition");
    files.write(path, "{");
    const auto broken = server::reload_data(config.bundle(), config.packs, *active).value();
    const auto again = server::reload_data(config.bundle(), config.packs, *broken).value();
    for (const auto& data : {broken, again}) {
        const auto& ids = data->recipe_book->advancement_ids;
        require(!ids.contains("t:value") && ids.contains("t:other"), "only the malformed advancement disappears");
    }
    files.write(path, upper);
    const auto fixed = server::reload_data(config.bundle(), config.packs, *again).value();
    const auto& book = *fixed->recipe_book;
    require(book.advancements.at(book.advancement_ids.at("t:value")).criteria.size() == 2, "repair the override");
}

CIRCUIT_TEST("unsupported pack functions and conditions fail reload with a Circuit diagnostic") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        const auto config = files.config(version);
        const auto active = app::load_world_data(config);
        const auto refused = [&](std::string path, std::string_view text, std::string_view reason) {
            files.write("more/data/t/" + path, text);
            const auto loaded = server::load_server_data(config.bundle(), config.packs);
            const auto next = server::reload_data(config.bundle(), config.packs, *active);
            require(!loaded && !next && loaded.error() == next.error() && next.error().contains("Circuit") &&
                    next.error().contains("file/more") && next.error().contains(path) && next.error().contains(reason),
                    next ? "unexpected success" : next.error());
            fs::remove(files.root / "more/data/t" / path);
        };
        refused("item_modifier/name.json", R"({"function":"set_name","name":{"selector":"@s"}})", "dynamic item text");
        refused("predicate/sneaking.json",
                R"({"condition":"entity_properties","entity":"this","predicate":{"flags":{"is_sneaking":true}}})", "is_sneaking");
        refused("loot_table/gift.json",
                R"({"pools":[{"rolls":1,"entries":[{"type":"item","name":"apple","functions":[{"function":"set_name","name":{"selector":"@s"}}]}]}]})",
                "dynamic item text");
    }
}

CIRCUIT_TEST("packs in the folder of a world join it at a start and keep the choice of a player") {
    using app::World;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        auto config = files.config(version);
        config.packs.packs = {files.root / "base"};
        config.packs.folder = config.world / "datapacks";
        const auto put = [&](const std::string& name, std::string_view text = "say a", bool described = true) {
            if (described) files.write("world/datapacks/" + name + "/pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"x"}})");
            files.write("world/datapacks/" + name + "/data/t/function/" + name + ".mcfunction", text);
        };
        const auto names = [](const World& world) {
            std::string out;
            for (const auto& pack : world.loaded_data()->packs->packs()) out += pack.name + " ";
            return out;
        };
        const auto stop = [](World& world) {
            world.advance();
            world.save(world.next_ticket(), World::SavePoint::shutdown);
        };
        put("mmm");
        put("bare", "say a", false);
        {
            World world(config, World::Open::play);
            require(names(world) == "base mmm ", "a new world takes what its folder holds: " + names(world));
            stop(world);
        }
        put("zzz");
        put("aaa");
        put("odd", "perf start"); // Circuit cannot run it
        {
            World world(config, World::Open::play);
            require(names(world) == "base mmm aaa zzz ", "new packs follow the others by name, but for one that Circuit cannot use: " + names(world));
            stop(world);
        }
        fs::remove_all(config.packs.folder / "odd");
        {
            World world(config, World::Open::play);
            require(names(world) == "base mmm aaa zzz ", "the same packs again: " + names(world));
            world.advance();
            put("kkk");
            world.reload({"file/mmm", "file/base", "file/zzz"}, world.next_ticket()).value();
            require(names(world) == "mmm base zzz " && world.disabled_packs() == std::vector<std::string>{"file/aaa", "file/kkk"},
                    "a choice turns off all that it leaves out: " + names(world));
            stop(world);
        }
        put("new");
        fs::remove_all(config.packs.folder / "zzz");
        {
            World world(config, World::Open::play);
            require(names(world) == "mmm base new " && world.disabled_packs() == std::vector<std::string>{"file/aaa", "file/kkk"},
                    "the order and the choice last, and a pack that is gone stops nothing: " + names(world));
            // A player asks for one that has just gone.
            world.advance();
            world.reload({"file/mmm", "file/base", "file/gone"}, world.next_ticket()).value();
            require(names(world) == "mmm base " && !world.reload({"file/../base"}, world.next_ticket()), names(world));
        }
    }
}

CIRCUIT_TEST("the packs that clients can choose follow the folder") {
    const Packs files;
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    server::PackFolder folder(bundle, {{}, {files.root / "base"}, {}, {}, files.root / "world"});
    using Entries = std::vector<server::PackFolder::Entry>;
    require(folder.list() == Entries{{"file/base", "x"}}, "no folder");
    files.write("world/b/pack.mcmeta", R"({"pack":{"pack_format":81,"description":"B"}})");
    files.write("world/a/pack.mcmeta", R"({"pack":{"pack_format":4,"description":"A"}})");
    files.write("world/base/pack.mcmeta", R"({"pack":{"pack_format":81,"description":"hidden"}})");
    files.write("world/torn/pack.mcmeta", "{");
    files.write("world/notes/readme.txt", "x");
    files.write("world/fake.zip", "x");
    files.write("world/plain.txt", "x");
    fs::create_directory_symlink(files.root / "more", files.root / "world/link");
    require(folder.list() == Entries{{"file/base", "x"}, {"file/a", "A"}, {"file/b", "B"}}, "readable packs by name");
    fs::remove_all(files.root / "world/a");
    require(folder.list() == Entries{{"file/base", "x"}, {"file/b", "B"}}, "a pack that is gone");
}

CIRCUIT_TEST("pack reload finishes a later save under the old packs before preparing clients") {
    using app::World;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        const auto config = files.config(version);
        World world(config, World::Open::play);
        world.advance();
        const auto original = world.loaded_data();
        auto stale = world.prepare_reload(server::pack_names(config.packs));
        auto change = world.prepare_reload({"file/base"});
        world.advance();
        const auto cut = world.engine().time();
        world.request_save(world.next_ticket(), {true, true, true});
        const auto before = world.engine().dump();
        const auto status = change.get()(world.next_ticket(), [&](auto) -> storage::Status {
            require(world.loaded_data() == original && world.checked() && world.checked()->trusted &&
                    world.checked()->tick == cut, "the intervening save was checked with its own packs");
            throw std::runtime_error("client preparation failed");
        });
        require(!status && status.error() == "client preparation failed" && world.loaded_data() == original &&
                world.engine().dump() == before, "a client exception leaves the latest tick intact");
        world.reload({"file/base"}, world.next_ticket()).value();
        const auto installed = world.loaded_data();
        const auto after = world.engine().dump();
        bool prepared = false;
        const auto refused = stale.get()(world.next_ticket(), [&](auto) -> storage::Status {
            prepared = true;
            return {};
        });
        require(!refused && !prepared && installed != original && world.loaded_data() == installed &&
                world.engine().dump() == after, "an older result cannot reinstall its selection");
    }
}

CIRCUIT_TEST("pack reload cannot publish a new generation from a read-only recovery") {
    using app::World;
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        const auto config = files.config(version);
        {
            World world(config, World::Open::play);
            world.advance();
            world.save(world.next_ticket(), World::SavePoint::shutdown);
        }
        storage::PosixFilesystem disk;
        const auto manifest = disk.read_file(config.world / "manifest").value();
        World reader(config, World::Open::existing);
        const auto old = reader.loaded_data();
        bool prepared = false;
        const auto status = reader.reload({"file/base"}, reader.next_ticket(), [&](auto) -> storage::Status {
            prepared = true;
            return {};
        });
        require(!status && !prepared && reader.loaded_data() == old &&
                disk.read_file(config.world / "manifest").value() == manifest, "no client or disk publication");
    }
}

CIRCUIT_TEST("pack reload keeps one due load across two installs and discards an unapplied selection on stop") {
    using app::World;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        const auto config = files.config(version);
        files.write("base/data/t/function/start.mcfunction", "time set 123");
        files.write("more/data/t/function/start.mcfunction", "time set 456");
        files.write("base/data/minecraft/tags/function/load.json", R"({"values":["t:start"]})");
        std::string installed;
        {
            World world(config, World::Open::play);
            world.advance();
            const auto both = server::pack_names(config.packs);
            const auto first = world.reload(both, world.next_ticket());
            require(first.has_value(), first ? "" : first.error());
            const auto second = world.reload({"file/base"}, world.next_ticket());
            require(second.has_value(), second ? "" : second.error());
            installed = world.loaded_data()->fingerprint();
            require(world.engine().dump().schedule.count("minecraft:load", true) == 1, "same id at the same time");
            auto pending = world.prepare_reload(both);
            world.save(world.next_ticket(), World::SavePoint::shutdown);
            require(!pending.get()(world.next_ticket(), {}), "stop prevents a late install");
        }
        World reopened(config, World::Open::play);
        require(reopened.loaded_data()->fingerprint() == installed &&
                reopened.engine().dump().schedule.count("minecraft:load", true) == 1, "only the installed stack was saved");
        reopened.advance();
        const auto after = reopened.engine().dump();
        require(after.schedule.empty() && after.day_time >= 123 && after.day_time < 126, "the due tag uses the final selection");
    }
}

CIRCUIT_TEST("pack reload skips a malformed wall table and binds the standing banner's nested reward") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        const auto config = files.config(version);
        const auto& bundle = config.bundle();
        const auto wall = gameplay::registry::find_block(bundle.schema.content_release, "minecraft:white_wall_banner").value();
        files.write("base/data/t/loot_table/fruit.json",
            R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:apple"}]}]})");
        files.write("base/data/minecraft/loot_table/blocks/white_banner.json",
            R"({"type":"minecraft:block","pools":[{"rolls":1,"entries":[{"type":"minecraft:loot_table","value":"t:fruit"}]}]})");
        const std::string path = "data/minecraft/loot_table/blocks/white_wall_banner.json";
        files.write("base/" + path,
            R"({"type":"minecraft:block","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:bread"}]}]})");
        const auto old = app::load_world_data(config);
        const auto drop = [&](const server::ServerData& data) {
            gameplay::loot::BreakContext ctx;
            ctx.data = data.game.get();
            return gameplay::loot::drops(data.game->block_loot.at(wall), ctx);
        };
        require(drop(*old) == std::vector<ItemStack>{{gameplay::items::bread, 1}}, "the explicit wall table wins");
        const auto check = [&](const server::ServerData& data) {
            const auto& packs = *data.packs;
            require(!packs.resources("loot_table")->contains("minecraft:blocks/white_wall_banner") &&
                    !data.game->reward_tables.contains("minecraft:blocks/white_wall_banner") &&
                    packs.notes().size() == 1 && packs.notes().front().starts_with("Skipping file/more (" + path + ")"),
                    "the skipped winner hides the lower wall id and names its file");
            require(drop(data) == std::vector<ItemStack>{{gameplay::items::apple, 1}} &&
                    data.loot.blocks == 2 && data.loot.refused.empty() && data.loot.refusals_by_block.empty(),
                    "the standing program serves both blocks");
        };
        for (const auto broken : {"{", R"({"type":"minecraft:block","pools":[{"rolls":1}]})"}) {
            files.write("more/" + path, broken);
            check(*app::load_world_data(config));
            check(*server::reload_data(bundle, config.packs, *old).value());
        }
    }
}

CIRCUIT_TEST("pack reload refuses an unresolved wall table even when its standing table works") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        const auto config = files.config(version);
        files.write("base/data/minecraft/loot_table/blocks/white_banner.json",
            R"({"type":"minecraft:block","pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:apple"}]}]})");
        const auto data = app::load_world_data(config);
        require(data->game->reward_tables.contains("minecraft:blocks/white_banner"), "valid standing table");
        files.write("more/data/minecraft/loot_table/blocks/white_wall_banner.json",
            R"({"type":"minecraft:block","pools":[{"rolls":1,"entries":[{"type":"minecraft:loot_table","value":"t:absent"}]}]})");
        const auto startup = app::load_world_data(config);
        const auto wall = gameplay::registry::find_block(config.bundle().schema.content_release, "minecraft:white_wall_banner").value();
        require(startup->packs->resources("loot_table")->contains("minecraft:blocks/white_wall_banner") &&
                !startup->game->block_loot.contains(wall), "the unresolved override cannot use the standing program");
        const auto fresh = server::reload_data(config.bundle(), config.packs, *data);
        require(!fresh && fresh.error().contains("minecraft:blocks/white_wall_banner"), "the wall reference must resolve");
    }
}

CIRCUIT_TEST("pack reload rebinds crafting positions by name with the official base pack") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const Packs files;
        auto config = files.config(version);
        const auto jar = test::official_jar(config.bundle().protocol == 772 ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4");
        if (!jar) continue;
        config.packs.vanilla_jar = jar;
        const auto data = app::load_world_data(config);
        files.write("base/data/a/recipe/aaa.json",
            R"({"type":"minecraft:crafting_shapeless","ingredients":["minecraft:dirt"],"result":{"id":"minecraft:apple"}})");
        files.write("base/data/t/tags/item/material.json", R"({"values":["minecraft:dirt"]})");
        files.write("base/data/t/advancement/test.json", R"({"criteria":{"c":{"trigger":"minecraft:impossible"}}})");
        files.write("base/data/t/predicate/test.json", R"({"condition":"minecraft:random_chance","chance":1})");
        files.write("base/data/t/item_modifier/test.json", R"({"function":"minecraft:set_count","count":5})");
        files.write("base/data/t/loot_table/test.json", R"({"pools":[]})");
        const auto fresh = server::reload_data(config.bundle(), config.packs, *data);
        require(fresh.has_value(), fresh ? "" : fresh.error());
        const auto& next = **fresh;
        require(next.recipe_book->advancement_ids.contains("t:test") && next.game->item_modifiers.contains("t:test") &&
                next.game->reward_tables.contains("t:test") && next.packs->tag("item", "t:material") &&
                next.packs->resources("predicate")->contains("t:test"), "whole stack was compiled");
        gameplay::WorldDump state;
        auto& player = state.players.emplace_back();
        player.known_crafting = {0};
        const auto& first = data->game->crafting.front().id;
        require(server::rebind_packs(state, *data, next).has_value() && player.knowledge.data().recipes.contains(first) &&
                player.known_crafting == std::vector<std::uint32_t>{1} && next.game->crafting.at(1).id == first,
                "old knowledge remains attached to the same recipe");
    }
}
} // namespace
