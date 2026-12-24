// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/spatial_jigsaw.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/structure_program.hpp"

namespace circuit::test {
namespace {
constexpr auto level = DimensionId::overworld;
constexpr ChunkPos edge{2, 1}, adjacent{1, 1};
std::optional<ColumnStructures> fresh(ChunkPos) { return {}; }

CIRCUIT_TEST("spatial jigsaw eligibility uses signed rotated midpoints and the projected ground anchor") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool stacked : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        jigsaw::spatial(pack, bundle, stacked);
        const auto data = jigsaw::load(bundle, pack);
        const auto field = server::read_spatial_preset(bundle, data, "lab:hollow", jigsaw::seed, true).value();
        const auto source = server::spatial_structure_program(bundle, jigsaw::seed, data, field, level).value();
        require(source->matches_terrain(field.get()) && !source->matches_terrain(nullptr) &&
                !server::spatial_structure_program(bundle, 0, data, field, level) &&
                !server::spatial_structure_program(bundle, jigsaw::seed, data, field, DimensionId::the_end),
                "dimension, terrain identity and seed all participate in admission");
        const auto replacement = Terrain::cache_columns(field);
        require(!source->matches_terrain(replacement.get()), "a separately assembled source requires rebinding");
        const auto check = [&](ChunkPos p, bool second) {
            const auto expected = jigsaw::sets[stacked || second ? 1 : 0];
            const auto predicted = source->predict(p).value();
            require(predicted == std::vector{expected}, "one eligible pool at each known start");
            const auto first = source->initial(p).value();
            const auto* entry = first.structures().start(expected);
            require(entry && entry->pieces.size() == 1 && entry->pieces.front().box.low.y == 47 &&
                    entry->pieces.front().box.high.y == 48, "biome at ground Y=48, minimum Y=47");
        };
        check(edge, false);
        check({-2, -2}, false);
        check({-3, -6}, true);
        check({-4, 1}, false);
        check({1, 5}, true);
        check({2, -2}, true);
        const auto west = source->column(adjacent, fresh).value();
        const auto& stage = west.origins.at(edge);
        const auto first = source->column(edge, fresh).value();
        require(first.writes.contains({32, 47, 16}) && west.writes.contains({31, 48, 17}),
                "rotated markers on opposite sides of the column boundary");
        const auto resumed = source->resume(edge, stage, [&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p == edge) return stage.structures();
            if (p == adjacent) return west.index;
            return {};
        }).value();
        require(resumed.index == first.index && resumed.writes == first.writes,
                "an earlier neighbouring column can preserve a spatial origin for later activation");
    }
}

CIRCUIT_TEST("a steep density surface projects the rigid starting piece before caves are cut") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool caves : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        jigsaw::spatial(pack, bundle, false, true);
        if (caves) {
            pack.replace(pack.plains, R"("carvers":[])", R"("carvers":["lab:cave"])");
            pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files.at(pack.plains);
            pack.files["data/lab/worldgen/configured_carver/cave.json"] =
                R"({"type":"minecraft:cave","config":{
                    "y":{"absolute":72},"lava_level":{"above_bottom":0},"replaceable":"minecraft:stone",
                    "probability":0.16,"yScale":1.0,"horizontal_radius_multiplier":1.0,
                    "vertical_radius_multiplier":1.0,"floor_level":-0.84}})";
            pack.save();
        }
        const auto data = jigsaw::load(bundle, pack);
        constexpr std::uint64_t seed = 835017;
        const auto field = server::read_spatial_preset(bundle, data, "lab:hollow", seed, true).value();
        const auto pass = server::spatial_structure_program(bundle, seed, data, field, level).value();
        const auto height = [&](ChunkPos pos, const std::string& name) {
            auto first = pass->initial(pos).value();
            const auto* start = first.structures().start(name);
            require(start && start->pieces.size() == 1, "the midpoint remains in the target biome");
            return 1 + start->pieces.front().box.low.y;
        };
        require(height({-2,-2}, "lab:frame") == 98 && height({-2,0}, "lab:frame") == 79 &&
                height({0,-3}, "lab:beam") == 79 && height({0,1}, "lab:frame") == 85,
                "projection at signed midpoints matches the two versions of the calibration world");
    }
}
} // namespace
} // namespace circuit::test
