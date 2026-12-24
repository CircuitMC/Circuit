// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../support/density_pack.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace {
using namespace circuit;
using test::DensityPack;
using test::require;
constexpr std::array wood{"oak", "birch", "spruce", "cherry"};

void setup(DensityPack& pack, std::array<std::string_view, 4> lists, bool filter) {
    constexpr std::array names{"plains", "desert", "forest", "taiga"};
    pack.forest();
    pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":319,
        "from_value":1.5,"to_value":-1.5})";
    const auto template_biome = pack.files.at(pack.plains);
    std::string biomes;
    for (std::size_t i = 0; i < lists.size(); ++i) {
        if (lists[i].empty()) break;
        if (i) biomes += ',';
        biomes += std::string("\"minecraft:") + names[i] + "\"";
        std::string features;
        for (char c : lists[i]) {
            if (!features.empty()) features += ',';
            features += std::string("\"lab:") + c + "\"";
        }
        const auto path = std::string("data/minecraft/worldgen/biome/") + names[i] + ".json";
        pack.files[path] = template_biome;
        pack.replace(path.c_str(), R"("lab:canopy")", features);
    }
    const auto scale = filter ? "0" : "2";
    pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
                 std::string(R"({"type":"minecraft:checkerboard","scale":)") + scale + R"(,"biomes":[)" + biomes + "]}");
    for (std::size_t i = 0; i < wood.size(); ++i) {
        const auto id = std::string(1, "abcd"[i]);
        const auto placed = "data/lab/worldgen/placed_feature/" + id + ".json";
        const auto tree = "data/lab/worldgen/configured_feature/" + id + ".json";
        pack.files[placed] = pack.files.at(pack.placement);
        pack.replace(placed.c_str(), "lab:straight", "lab:" + id);
        if (filter)
            pack.replace(placed.c_str(), R"("WORLD_SURFACE_WG"}])", R"("WORLD_SURFACE_WG"},{"type":"minecraft:biome"}])");
        pack.files[tree] = pack.files.at(pack.tree);
        pack.replace(tree.c_str(), "birch_log", std::string(wood[i]) + "_log");
        pack.replace(tree.c_str(), "oak_leaves", std::string(wood[i]) + "_leaves");
        pack.replace(tree.c_str(), R"("base_height":5)", R"("base_height":)" + std::to_string(4 + i));
        pack.replace(tree.c_str(), R"("height_rand_a":3)", R"("height_rand_a":)" + std::to_string(i % 2));
        if (i != 1) pack.replace(tree.c_str(), "fancy_foliage_placer", "blob_foliage_placer");
    }
}

std::uint8_t code(const contracts::VersionBundle& bundle, gameplay::BlockState state) {
    namespace reg = gameplay::registry;
    if (state.is_air()) return 0;
    if (state == gameplay::blocks::stone()) return 1;
    if (state == gameplay::expand_flat_layers(bundle, gameplay::FlatLayers{{"minecraft:dirt", 1}}).value().front()) return 2;
    for (std::uint8_t i = 0; i < wood.size(); ++i) {
        const auto block = [&](std::string suffix) {
            return reg::find_block(bundle.schema.content_release, std::string(wood[i]) + suffix).value();
        };
        const std::array axis{reg::Property{"axis", "y"}};
        if (state == gameplay::BlockState::registered(reg::state_of(block("_log"), axis).value())) return 4 + i;
        for (int d = 1; d <= 7; ++d) {
            const std::array fields{reg::Property{"distance", std::to_string(d)},
                                    reg::Property{"persistent", "false"}, reg::Property{"waterlogged", "false"}};
            const auto leaf = reg::state_of(block("_leaves"), fields).value();
            if (state == gameplay::BlockState::registered(leaf)) return 8 + 14 * i + d - 1;
        }
    }
    return 255;
}

void observed(std::array<std::string_view, 4> lists, std::int64_t seed, std::uint64_t expected, bool filter = true) {
    DensityPack pack;
    setup(pack, lists, filter);
    pack.save();
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        const auto loaded = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
        const auto terrain = server::read_spatial_preset(b, loaded, "lab:hollow", seed, true).value();
        std::array<std::uint8_t, 256> values;
        values.fill(255);
        const auto palette = terrain->palette();
        for (std::size_t i = 0; i < palette.size(); ++i) values[i] = code(b, palette[i]);
        // These codes cover logs, foliage species and every leaf distance.
        // The reference is the observed canopy with distances shortened by
        // a separate six-face walk from the logs, including a ring of
        // neighbours for boundary paths. A Java save can retain longer
        // distances. Imported differences are tested by the storage suite.
        std::uint64_t digest = 14695981039346656037ULL;
        for (int x = 252; x < 260; ++x) {
            for (int z = 1; z < 5; ++z) {
                for (const auto id : terrain->column({x, z})) {
                    require(values[id] != 255, "unrecognized reference material");
                    digest = (digest ^ values[id]) * 1099511628211ULL;
                }
            }
        }
        require(digest == expected, "32 columns match the observed trees with canonical distances");
    }
}

CIRCUIT_TEST("woodland streams distinguish disjoint and unfiltered placements on opposite sides of a region") {
    observed({"a", "b"}, 5439189, 0x4de47615037012e4ULL);
    // At the region boundary the two Java approaches can
    // choose different species at the same position. Use west first.
    observed({"a", "b"}, 156336982, 0xa07cf6285576c57aULL, false);
}

CIRCUIT_TEST("woodland streams preserve feature order across shared and intersecting placement lists") {
    observed({"ab", "bc"}, -296117501, 0xce4c2daaa8acbd15ULL);
    observed({"a", "b", "ac", "adb"}, 12317477, 0xc8cab987cc312446ULL);
}
} // namespace
