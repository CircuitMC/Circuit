// SPDX-License-Identifier: AGPL-3.0-only
// Saved worlds whose items and paintings use entries that data packs add:
// the file with their numbers, packs that change and packs that are gone.
#include "../../app/world.hpp"
#include "../support/check.hpp"
#include <circuit/gameplay/items.hpp>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <unistd.h>

namespace circuit::test {
namespace {
using namespace contracts;
using app::World;
namespace fs = std::filesystem;
constexpr auto names = "registry-entries.txt";

struct PackWorld {
    fs::path root;
    app::Config config;
    PackWorld(bool modern, const char* jar) {
        auto name = (fs::temp_directory_path() / "circuit-packs-XXXXXX").string();
        require(::mkdtemp(name.data()) != nullptr, "create a temporary directory");
        root = name;
        config = app::parse_config("entity-namespace=63f9ab5a-38ea-4024-b27d-e4754881f540\nplayer-rules=v15\nfloor-y=0\n"
                                   "log-sync-ticks=1\ngame-rule.spawnChunkRadius=0\n");
        config.version = modern ? "java-1.21.8" : "java-1.21.4";
        config.world = root / "world";
        config.packs.vanilla_jar = jar;
        config.packs.packs = {root / "lab"};
        put("lab", "pack.mcmeta", std::format(R"({{"pack":{{"description":"","pack_format":{}}}}})", modern ? 81 : 61));
    }
    ~PackWorld() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void put(const std::string& pack, const std::string& path, std::string_view text) const {
        const auto file = root / pack / path;
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    }
    void painting(const std::string& name, int width, int height, const std::string& pack = "lab") const {
        put(pack, "data/lab/painting_variant/" + name + ".json",
            std::format(R"({{"asset_id":"lab:{}","width":{},"height":{}}})", name, width, height));
    }
    void enchantment(const std::string& name, const std::string& pack = "lab") const {
        put(pack, "data/lab/enchantment/" + name + ".json",
            std::format(R"({{"description":"{}","supported_items":"minecraft:stick","weight":1,"max_level":3,"anvil_cost":1,)"
                        R"("min_cost":{{"base":1,"per_level_above_first":1}},"max_cost":{{"base":9,"per_level_above_first":1}},)"
                        R"("slots":["any"]}})", name));
    }
    std::string sidecar() const {
        std::ifstream in(config.world / names, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
    // A stone wall with the painting in front of it, and the stick on the floor.
    void furnish(const std::string& variant, const std::string& enchantment) const {
        World w(config, World::Open::play);
        const auto& data = *w.loaded_data();
        w.commands().admit(AddTicket{1000, {0, 0}, 0, TicketType::unknown, 31}).value();
        w.advance();
        for (int x = 0; x < 6; ++x)
            for (int y = 0; y < 6; ++y)
                w.commands().admit(SetBlock{{x, y + 1, 5}, gameplay::blocks::stone().raw()}).value();
        w.advance();
        SummonEntity art{"minecraft:painting", {2.5, 3.5, 4.5}, {}};
        auto& object = art.hanging.emplace().object;
        object.cell = {2, 3, 4};
        object.face = Direction::north;
        object.hang(data.components.painting(variant));
        art.position = object.center(true);
        w.commands().admit(art).value();
        ItemStack stick{gameplay::items::stick, 1};
        stick.components = data.game->enchanted({{enchantment, 2}}).value();
        w.commands().admit(SpawnItem{{12.5, 1, 12.5}, {}, stick}).value();
        w.advance();
        w.save(1100);
    }
    // The painting and the enchantment that the world shows now.
    struct Seen {
        std::string painting, enchantment;
        int width{}, height{};
        bool operator==(const Seen&) const = default;
        std::string text() const { return std::format("{} {}x{} and {}", painting, width, height, enchantment); }
    };
    Seen seen(World::Open mode = World::Open::play) const {
        World w(config, mode);
        const auto& data = *w.loaded_data();
        Seen out;
        for (const auto& e : w.engine().dump().overworld().entities) {
            if (e.kind == gameplay::EntityKind::painting) {
                const auto& d = e.wall().object;
                out.painting = data.components.painting_name(d.painting()).value_or("?");
                out.width = d.painting().width();
                out.height = d.painting().height();
                require(e.position == d.center(true), "the painting hangs in the middle of its size");
            } else if (e.kind == gameplay::EntityKind::item) {
                const auto held = data.game->enchantments_of(e.item().stack.components, false);
                require(held.size() == 1 && held.front().second == 2, "the stick keeps its level");
                out.enchantment = data.components.name_of("enchantment", held.front().first).value_or("?");
            }
        }
        return out;
    }
    std::string refusal() const {
        try {
            World w(config, World::Open::play);
        } catch (const std::exception& e) {
            return e.what();
        }
        return {};
    }
};

template<class F> void both(F&& run) {
    for (const bool modern : {false, true})
        if (const auto* jar = official_jar(modern ? "CIRCUIT_VANILLA_JAR_1_21_8" : "CIRCUIT_VANILLA_JAR_1_21_4")) {
            PackWorld world(modern, jar);
            world.painting("mill", 2, 1);
            world.enchantment("keen");
            run(world);
        }
}

CIRCUIT_TEST("a saved world names the pack entries behind its numbers and refuses to start without them") {
    both([](PackWorld& world) {
        world.furnish("lab:mill", "lab:keen");
        const PackWorld::Seen before{"lab:mill", "lab:keen", 2, 1};
        const auto after = world.seen();
        require(after == before, "the same packs give the same world, not " + after.text());
        require(world.sidecar() == "enchantment lab:keen\npainting_variant lab:mill\n" ||
                world.sidecar() == "painting_variant lab:mill\nenchantment lab:keen\n", world.sidecar());
        const auto kept = world.sidecar();
        fs::remove(world.config.world / names);
        const auto why = world.refusal();
        require(why.contains(names) && why.contains("backup"), "refused: " + why);
        require(!fs::exists(world.config.world / names), "a refusal writes nothing");
        std::ofstream(world.config.world / names) << kept;
        require(world.seen() == before, "the restored file opens the world again");
        // An operator who has no backup can choose to number them anew.
        std::ofstream(world.config.world / names, std::ios::trunc).flush();
        require(world.seen() == before && world.sidecar() == kept, "numbered anew by name");
        std::ofstream(world.config.world / names, std::ios::trunc) << "painting_variant lab:mi";
        require(world.refusal().contains(names), "a truncated file is refused");
    });
}

CIRCUIT_TEST("a world without pack entries accepts its first pack of them without a file") {
    both([](PackWorld& world) {
        world.furnish("minecraft:courbet", "minecraft:sharpness");
        fs::remove(world.config.world / names);
        require(world.seen() == PackWorld::Seen{"minecraft:courbet", "minecraft:sharpness", 2, 1} &&
                world.sidecar().contains("lab:mill"), "only the game's own entries are in use");
    });
}

CIRCUIT_TEST("saved numbers of pack entries win over the order of changed packs") {
    both([](PackWorld& world) {
        world.painting("zoo", 1, 2);
        world.enchantment("zeal");
        world.furnish("lab:zoo", "lab:zeal");
        const auto before = world.seen();
        require(before == PackWorld::Seen{"lab:zoo", "lab:zeal", 1, 2}, "the last entries of the order, not " + before.text());
        // Entries that sort first arrive in another pack, and others go.
        world.put("more", "pack.mcmeta", R"({"pack":{"description":"","pack_format":71,"supported_formats":[61,81]}})");
        world.painting("abbey", 3, 3, "more");
        world.enchantment("awe", "more");
        world.config.packs.packs = {world.root / "more", world.root / "lab"};
        fs::remove(world.root / "lab/data/lab/painting_variant/mill.json");
        fs::remove(world.root / "lab/data/lab/enchantment/keen.json");
        require(world.seen() == before && world.seen() == before, "the same painting and enchantment");
        const auto text = world.sidecar();
        require(text.find("lab:mill") < text.find("lab:zoo") && text.find("lab:zoo") < text.find("lab:abbey") &&
                text.find("lab:keen") < text.find("lab:zeal") && text.find("lab:zeal") < text.find("lab:awe"), text);
        // Another size of the same painting moves it to its new middle.
        world.painting("zoo", 2, 2);
        require(world.seen() == PackWorld::Seen{"lab:zoo", "lab:zeal", 2, 2}, "the painting follows its definition");
    });
}

CIRCUIT_TEST("a painting whose pack is gone becomes the first of the registry and an enchantment keeps its name") {
    both([](PackWorld& world) {
        world.furnish("lab:mill", "lab:keen");
        const auto packs = world.config.packs.packs;
        world.config.packs.packs.clear();
        const PackWorld::Seen without{"minecraft:alban", "lab:keen", 1, 1};
        require(world.seen() == without, "without any pack");
        require(world.sidecar().contains("lab:mill"), "the numbers stay taken");
        world.config.packs.packs = packs;
        require(world.seen() == without, "the painting stays what it became");
        // Without the file nothing tells what the numbers were.
        fs::remove(world.config.world / names);
        world.config.packs.packs.clear();
        require(!world.refusal().empty(), "neither packs nor the file name the enchantment");
    });
}
} // namespace
} // namespace circuit::test
