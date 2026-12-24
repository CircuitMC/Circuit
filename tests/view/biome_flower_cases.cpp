// SPDX-License-Identifier: AGPL-3.0-only
// Flowers of data packs that bone meal on grass asks for in a tick.
#include "../../src/server/biome_flowers.hpp"
#include "../support/density_pack.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <format>

namespace circuit::test {
namespace {
using namespace contracts;

CIRCUIT_TEST("a pack's flower that needs too much work grows nothing and ends nothing") {
    for (const auto* release : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(release, portal_rules);
        DensityPack pack;
        const std::string poppy = R"({"type":"minecraft:simple_block","config":{"to_place":{"type":"minecraft:simple_state_provider",
            "state":{"Name":"minecraft:poppy"}}}})";
        const auto patch = [](std::string_view type, int tries, const std::string& feature) {
            return std::format(R"({{"type":"minecraft:{}","config":{{"tries":{},"xz_spread":0,"y_spread":0,
                "feature":{{"feature":{},"placement":[]}}}}}})", type, tries, feature);
        };
        // 4096 times 4096 poppies are more than the work a feature may do.
        pack.files["data/lab/worldgen/configured_feature/endless.json"] =
            patch("flower", 1, patch("random_patch", 4096, patch("random_patch", 4096, poppy)));
        pack.files["data/lab/worldgen/configured_feature/small.json"] = patch("flower", 1, poppy);
        for (const std::string name : {"endless", "small"})
            pack.files["data/lab/worldgen/placed_feature/" + name + ".json"] = std::format(R"({{"feature":"lab:{}","placement":[]}})", name);
        pack.replace(DensityPack::plains, "[],[]]", R"([],["lab:endless","lab:small"]])");
        pack.save();
        const auto packs = data::DataPacks::load(bundle, {{}, {pack.root}}, {});
        require(packs.has_value(), packs ? "" : packs.error());
        const auto flowers = server::biome_flowers(bundle, *packs);
        const auto plains = flowers.find("minecraft:plains");
        require(plains != flowers.end() && plains->second.size() == 2, "both flowers of the biome");
        const auto id = gameplay::registry::find_block(bundle.schema.content_release, "grass_block").value();
        const auto grass = gameplay::BlockState::registered(gameplay::registry::block(id).default_state);
        std::size_t read = 0;
        const gameplay::GrowthRead world = [&](BlockPos p) {
            ++read;
            return p.y < 64 ? grass : gameplay::blocks::air();
        };
        gameplay::LevelRandom random(0);
        require(!(*plains->second[0])({8, 64, 8}, world, random), "nothing grows");
        require(read > 0, "it was tried");
        const auto one = (*plains->second[1])({8, 64, 8}, world, random);
        require(one && one->size() == 1, "the other flower still grows");
    }
}
} // namespace
} // namespace circuit::test
