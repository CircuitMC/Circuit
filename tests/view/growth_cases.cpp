// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/feature_program.hpp"
#include "../support/density_pack.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/rules.hpp>
#include <algorithm>
#include <map>

namespace circuit::test {
namespace {
using namespace contracts;
namespace registry = gameplay::registry;

std::string_view name(gameplay::BlockState block) {
    return registry::game_name(registry::block_of(gameplay::physics::registry_state_of(block).value()).value());
}

std::string distance(gameplay::BlockState block) {
    for (const auto& [key, value] : registry::properties(gameplay::physics::registry_state_of(block).value()))
        if (key == "distance") return value;
    return {};
}

CIRCUIT_TEST("features and placements replace the same pale garden and spring blocks") {
    // collision/replaceable-*.txt gives one answer for every state of a block.
    for (const std::string_view release : {"1.21.4", "1.21.8"}) {
        server::features::Materials materials;
        const auto check = [&](std::string_view block, bool replaceable) {
            const auto slot = materials.add(release, block);
            require(materials[slot].replaceable == replaceable &&
                    gameplay::block_replaceable(materials[slot].block) == replaceable, block);
        };
        check("minecraft:resin_clump", true);
        check("minecraft:pale_hanging_moss", false);
        check("minecraft:pale_moss_carpet", false);
        if (release == "1.21.8") {
            check("minecraft:short_dry_grass", true);
            check("minecraft:tall_dry_grass", true);
            check("minecraft:leaf_litter", true);
            check("minecraft:bush", true);
            check("minecraft:firefly_bush", false);
            check("minecraft:wildflowers", false);
            check("minecraft:cactus_flower", false);
        }
    }
}

CIRCUIT_TEST("live growth rejects nested features that require a terrain profile") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        DensityPack pack;
        pack.files["data/minecraft/tags/block/logs.json"] = R"({"values":[]})";
        pack.files["data/lab/worldgen/configured_feature/snow.json"] = R"({"type":"minecraft:freeze_top_layer","config":{}})";
        pack.files["data/lab/worldgen/configured_feature/nested.json"] = R"({"type":"minecraft:simple_random_selector",
            "config":{"features":[{"feature":"lab:snow","placement":[]}]}})";
        pack.save();
        const auto packs = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
        for (auto id : {"lab:snow", "lab:nested"}) {
            bool refused = false;
            try { (void)server::features::compile_live_feature(b, packs, id, b.world, b.world, {}); }
            catch (const std::invalid_argument& e) { refused = std::string_view(e.what()).contains("terrain"); }
            require(refused, id);
        }
    }
}

CIRCUIT_TEST("a shared mushroom tag keeps the release difference at the cobweb") {
    for (auto release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(release, portal_rules);
        DensityPack pack;
        pack.files["data/minecraft/tags/block/logs.json"] = R"({"values":[]})";
        pack.files["data/minecraft/tags/block/replaceable_by_mushrooms.json"] = R"({"values":["minecraft:air"]})";
        pack.files["data/lab/worldgen/configured_feature/red.json"] = R"({"type":"minecraft:huge_red_mushroom","config":{
            "stem_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:mushroom_stem"}},
            "cap_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:red_mushroom_block"}}}})";
        pack.save();
        const auto packs = data::DataPacks::load(b, {{}, {pack.root}},
            [](std::string_view registry, std::string_view) { return registry == "block" ? std::optional{true} : std::nullopt; }).value();
        const auto grow = server::features::compile_growth(b, packs, "lab:red");
        const auto block = [&](std::string_view id) {
            return gameplay::BlockState::registered(registry::block(*registry::find_block(b.schema.content_release, id)).default_state);
        };
        const auto dirt = block("minecraft:dirt"), web = block("minecraft:cobweb");
        gameplay::LevelRandom random(0);
        const auto result = grow({88, 1, 8}, [&](BlockPos p) {
            if (!p.y) return dirt;
            return p.x == 90 && p.z == 8 ? web : gameplay::blocks::air();
        }, random);
        require(result && std::ranges::any_of(*result, [](const auto& cell) { return name(cell.state) == "red_mushroom_block"; }),
                "a red cap");
        const bool replaced = std::ranges::any_of(*result, [](const auto& cell) {
            return cell.pos.x == 90 && cell.pos.z == 8 && name(cell.state) == "red_mushroom_block";
        });
        require(replaced == (b.protocol == 769), "tree_mushroom_over in both releases");
    }
}

CIRCUIT_TEST("one tree grows from a level's random state without touching the world") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        DensityPack pack;
        pack.files["data/minecraft/tags/block/logs.json"] = R"({"values":["minecraft:oak_log"]})";
        pack.files["data/lab/worldgen/configured_feature/oak.json"] = R"({"type":"minecraft:tree","config":{
            "decorators":[],"dirt_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:dirt"}},
            "foliage_placer":{"type":"minecraft:blob_foliage_placer","height":3,"offset":0,"radius":2},
            "foliage_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_leaves",
              "Properties":{"distance":"7","persistent":"false","waterlogged":"false"}}},
            "force_dirt":false,"ignore_vines":true,
            "minimum_size":{"type":"minecraft:two_layers_feature_size","limit":1,"lower_size":0,"upper_size":1},
            "trunk_placer":{"type":"minecraft:straight_trunk_placer","base_height":4,"height_rand_a":2,"height_rand_b":0},
            "trunk_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_log",
              "Properties":{"axis":"y"}}}}})";
        pack.save();
        const auto packs = data::DataPacks::load(bundle, {{}, {pack.root}},
            [](std::string_view registry, std::string_view) { return registry == "block" ? std::optional{true} : std::nullopt; }).value();
        const auto grow = server::features::compile_growth(bundle, packs, "lab:oak");
        const BlockPos root{15, 70, -1}; // the crown reaches four columns
        const auto grass = registry::find_block(bundle.schema.content_release, "minecraft:grass_block").value();
        const auto meadow = [&](BlockPos p) {
            return p.y < 70 ? gameplay::BlockState::registered(registry::block(grass).default_state) : gameplay::blocks::air();
        };
        std::map<int, int> heights;
        for (std::int64_t seed = 0; seed < 40; ++seed) {
            gameplay::LevelRandom random(seed), again(seed), plain(seed);
            const auto tree = grow(root, meadow, random);
            require(tree && *tree == *grow(root, meadow, again) && random.state() == again.state() &&
                    random.state() != plain.state(), "the same state grows the same tree");
            // base_height + nextInt(height_rand_a + 1) + nextInt(height_rand_b + 1)
            const int height = 4 + plain.next_int(3);
            int logs = 0;
            for (const auto& block : *tree) {
                if (name(block.state) == "oak_log") {
                    ++logs;
                    require(block.pos.x == root.x && block.pos.z == root.z, "a straight trunk");
                } else if (name(block.state) == "oak_leaves") {
                    const int away = std::abs(block.pos.x - root.x) + std::abs(block.pos.z - root.z) +
                                     std::max(0, block.pos.y - (root.y + height - 1));
                    require(distance(block.state) == std::to_string(away), "leaves know their log");
                } else require(name(block.state) == "dirt" && block.pos == BlockPos{15, 69, -1}, "earth below the trunk");
                require(std::ranges::count(*tree, block.pos, &gameplay::GrownBlock::pos) == 1, "one entry per cell");
            }
            require(logs == height, "the trunk drawn from the level");
            ++heights[logs];
        }
        require(heights.size() == 3, "all three heights occur");
        {
            // One of the four columns below the crown is not loaded.
            gameplay::LevelRandom random(0);
            require(!grow(root, [&](BlockPos p) {
                return p.x >= 16 ? gameplay::BlockState::unloaded_sentinel() : meadow(p);
            }, random), "no room beside a column that is not loaded");
        }
        gameplay::LevelRandom random(1);
        const auto roof = [&](BlockPos p) { return p.y == 72 ? gameplay::blocks::stone() : meadow(p); };
        require(!grow(root, roof, random), "no room under a roof");
        bool refused = false;
        try { (void)server::features::compile_growth(bundle, packs, "lab:elm"); }
        catch (const std::invalid_argument&) { refused = true; }
        require(refused, "an unknown feature");
    }
}
} // namespace
} // namespace circuit::test
