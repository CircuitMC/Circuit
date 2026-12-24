// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <limits>

namespace {
using namespace circuit::gameplay;
using circuit::contracts::BundleRegistry;
using circuit::test::require;

CIRCUIT_TEST("flat layer expansion resolves block names for each release in bottom-up order") {
    const FlatLayers layers{{"minecraft:bedrock", 1}, {"minecraft:dirt", 2}, {"minecraft:grass_block", 1},
                            {"minecraft:air", 3}, {"minecraft:stone", 1}, {"minecraft:sandstone", 2},
                            {"minecraft:cobblestone", 1}, {"minecraft:obsidian", 1}, {"minecraft:glass", 1}};
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto states = expand_flat_layers(bundle, layers);
        require(states && states->size() == 13, "one state per row including air");
        std::size_t row = 0;
        for (const auto& layer : layers) {
            for (int n = 0; n < layer.height; ++n) {
                const auto state = (*states)[row++];
                require(BlockState::decode(state.raw()) == state, "state survives decoding");
                if (state.type() == BlockType::other) {
                    const auto block = registry::find_block(bundle.schema.content_release, layer.block);
                    require(block && registry::block(*block).default_state == state.registry_state(), "default state");
                }
            }
        }
        require((*states)[1] == (*states)[2] && (*states)[4] == blocks::air() && (*states)[6] == blocks::air() &&
                (*states)[7] == blocks::stone() && (*states)[11] == blocks::obsidian() && states->back() == blocks::glass(),
                "native blocks and gaps retain their order");
    }
}

CIRCUIT_TEST("flat terrain resolves the complete plain cube set and rejects blocks requiring placement work") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        std::size_t accepted = 0;
        for (std::uint32_t block = 0; block < registry::block_count(); ++block) {
            const auto name = "minecraft:" + std::string(registry::game_name(block));
            if (registry::find_block(bundle.schema.content_release, name) != block) continue;
            const auto rows = expand_flat_layers(bundle, FlatLayers{{name, 1}});
            if (!rows) continue;
            const auto state = rows->at(0);
            require(rows->size() == 1 && BlockState::decode(state.raw()) == state, "reversible row");
            if (state.type() == BlockType::other)
                require(state.registry_state() == registry::block(block).default_state, "the selected release's state");
            ++accepted;
        }
        require(accepted == 214, "206 ordinary blocks, five soils, stone, obsidian and glass");
        for (const auto* name : {"granite", "minecraft:Granite", "mod:granite", "minecraft:granite[]", "minecraft:iron_ore ",
                                 "minecraft:gravel", "minecraft:cyan_concrete_powder", "minecraft:oak_log", "minecraft:spawner",
                                 "minecraft:oak_slab", "minecraft:tnt", "minecraft:budding_amethyst", "minecraft:crimson_nylium",
                                 "minecraft:cut_copper", "minecraft:brain_coral_block", "minecraft:sea_lantern"}) {
            require(!expand_flat_layers(bundle, FlatLayers{{name, 1}, {"minecraft:glass", 1}}),
                    "unsupported interior layer");
        }
    }
}

CIRCUIT_TEST("flat layer validation rejects geometry overflow and unsupported terrain") {
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        const auto check = [&](const FlatLayers& layers) { return expand_flat_layers(bundle, layers).has_value(); };
        require(check({{"minecraft:stone", bundle.world.height - 2}}), "exact spawn clearance");
        require(!check({{"minecraft:stone", bundle.world.height - 2}, {"minecraft:glass", 1}}), "reserve headroom");
        require(!check({{"minecraft:stone", 1}, {"minecraft:dirt", std::numeric_limits<std::int32_t>::max()}}), "sum");
        require(!check({}) && !check({{"minecraft:stone", 0}}) && !check({{"minecraft:stone", -1}}), "positive height");
        for (const auto* block : {"minecraft:water", "minecraft:chest", "minecraft:air", "minecraft:unknown", "other:stone"})
            require(!check({{"minecraft:stone", 1}, {block, 1}}), "no unsupported layers or trailing air");
    }
}
} // namespace
