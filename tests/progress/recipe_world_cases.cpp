// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/world.hpp"
#include "../support/check.hpp"
#include "../support/density_pack.hpp"
#include "../support/scenario.hpp"
#include "../anvil/column_fixture.hpp"

namespace {
using namespace circuit;
using namespace circuit::test;
using app::World;
constexpr PlayerKey reader{81, 23};

app::Config rulebook(const char* version) {
    auto config = app::parse_config("floor-y=-61\nseed=41\nlog-sync-ticks=20\ngame-rule.spawnChunkRadius=0\n"
                                   "player-rules=v15\nentity-namespace=cccd163e-d395-4b9b-a4c8-046d64a75065\n");
    config.version = version;
    return config;
}

CIRCUIT_TEST("limited crafting follows saved recipe names across pack changes") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        column_fixture::Directory disk;
        DensityPack pack;
        std::erase_if(pack.files, [](const auto& file) { return file.first != "pack.mcmeta"; });
        auto config = rulebook(version);
        config.world = disk.root / "world";
        config.packs.packs.push_back(pack.root);
        const auto known = "data/lab/recipe/known.json";
        const auto recipe = R"({"type":"minecraft:crafting_shapeless","ingredients":["minecraft:dirt"],"result":{"id":"minecraft:stick"}})";
        pack.files[known] = recipe;
        pack.save();
        KnowledgeData progress;
        progress.recipes.emplace("lab:known", true);
        progress.advancements["lab:step"]["first"] = 123456;
        const auto journal = Knowledge::make(progress).value();
        {
            World world(config, World::Open::play);
            world.commands().admit(KnowRecipes{reader, {0}, true, true, journal}).value();
            world.advance();
            world.save(world.next_ticket(), World::SavePoint::shutdown);
        }
        const auto reopen = [&](std::vector<std::uint32_t> expected) {
            pack.save();
            World world(config, World::Open::play);
            const auto body = world.engine().player(reader);
            require(body && body->knowledge == journal, "named progress, timestamps and highlights survive");
            const auto& data = *world.loaded_data();
            require(server::crafting_indices(*data.game, journal) == expected &&
                    body->known_crafting == expected, "only lab:known may be crafted");
            world.advance();
            world.save(world.next_ticket(), World::SavePoint::shutdown);
        };
        pack.files["data/lab/recipe/first.json"] =
            R"({"type":"minecraft:crafting_shapeless","ingredients":["minecraft:stone"],"result":{"id":"minecraft:diamond"}})";
        reopen({1});
        pack.files.erase(known);
        require(std::filesystem::remove(pack.root / known), "remove the test recipe");
        reopen({});
        pack.files[known] = recipe;
        reopen({1});
        reopen({1});
    }
}
} // namespace
