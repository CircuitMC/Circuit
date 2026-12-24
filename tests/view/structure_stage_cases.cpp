// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/spatial_jigsaw.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/structure_program.hpp"

namespace circuit::test {
namespace {
constexpr ChunkPos west{1, 1}, east{2, 1};
constexpr auto level = DimensionId::overworld;
std::optional<ColumnStructures> missing(ChunkPos) { return {}; }

BlockState cell(const Terrain& terrain, BlockPos p) {
    const auto cells = terrain.column(chunk_of(p));
    const auto at = (p.y - terrain.shape().min_y) * 256 + (p.z & 15) * 16 + (p.x & 15);
    return terrain.palette()[cells.at(at)];
}

void decorate(DensityPack& pack) {
    pack.files["data/lab/worldgen/configured_feature/glass.json"] =
        R"({"type":"minecraft:simple_block","config":{"to_place":{"type":"minecraft:simple_state_provider",)"
        R"("state":{"Name":"minecraft:glass"}}}})";
    pack.files["data/lab/worldgen/placed_feature/before.json"] =
        R"({"feature":"lab:glass","placement":[{"type":"minecraft:fixed_placement","positions":[[32,47,16]]}]})";
    // This placement only succeeds if it observes the piece's gold cell.
    pack.files["data/lab/worldgen/placed_feature/after.json"] =
        R"({"feature":"lab:glass","placement":[{"type":"minecraft:fixed_placement","positions":[[31,48,17]]},)"
        R"({"type":"minecraft:block_predicate_filter","predicate":{"type":"minecraft:matching_blocks",)"
        R"("blocks":"minecraft:gold_block"}}]})";
    for (const auto* biome : {DensityPack::plains, "data/minecraft/worldgen/biome/desert.json"})
        pack.replace(biome, "[[],[],[],[],[],[],[],[],[],[],[]]",
                     R"([[],[],[],["lab:before"],["lab:after"],[],[],[],[],[],[]])");
    pack.save();
}

CIRCUIT_TEST("surface pieces observe the original scan and precede their own decoration step") {
    constexpr BlockPos cap{31, 48, 17}, base{32, 47, 16};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        jigsaw::spatial(pack, bundle);
        decorate(pack);
        const auto data = jigsaw::load(bundle, pack);
        const auto build = [&](bool structures) {
            return server::read_spatial_preset(bundle, data, "lab:hollow", jigsaw::seed, true,
                                                ClimateTies::column, structures).value();
        };
        const auto disabled = build(false);
        require(!disabled->structures() && cell(*disabled, base) == blocks::glass() &&
                cell(*disabled, cap) == blocks::air(), "step 3 runs and step 4 has no gold to replace");
        const auto field = Terrain::cache_columns(build(true));
        const auto& pass = field->structures();
        require(pass && pass->matches_terrain(field.get()) && !pass->matches_terrain(disabled.get()),
                "cache preserves the bound stage, a different source does not");
        require(cell(*field, cap) == blocks::glass() && cell(*field, base) != blocks::glass() &&
                cell(*field, base) != blocks::stone(), "the piece followed the first edit and preceded the second");
        const auto from_west = pass->column(west, missing).value();
        const auto& start = from_west.origins.at(east);
        require(from_west.index && from_west.writes.empty(), "activation does not restore covered cells");
        const auto resumed = pass->resume(east, start, [&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p == east) return start.structures();
            if (p == west) return from_west.index;
            return {};
        }).value();
        require(resumed.writes.empty() && resumed.index == pass->column(east, missing).value().index,
                "a real sibling start closes the seam without new edits");
        const auto erased = [](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p == east) return ColumnStructures{};
            return {};
        };
        require(!pass->column(west, erased) && !pass->column({0, 1}, erased),
                "a saved absence blocks a phantom start both inside the piece and in its feature neighbourhood");
        const auto cold = build(true);
        require(!pass->matches_terrain(cold.get()) && cold->column(east) == field->column(east) &&
                cold->column(west) == field->column(west), "reverse construction order is stable");
    }
}

CIRCUIT_TEST("wet structure origins use the first free cell above the global fluid") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        jigsaw::spatial(pack, bundle);
        pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":64)");
        pack.save();
        const auto data = jigsaw::load(bundle, pack);
        const auto field = server::read_spatial_preset(bundle, data, "lab:hollow", jigsaw::seed, true,
                                                        ClimateTies::column, true).value();
        const auto phase = field->structures();
        require(phase && !field->structure_survey(), "the finished field is sealed");
        auto first = phase->initial(east).value();
        const auto* start = first.structures().start("lab:frame");
        require(start && start->pieces.size() == 1 && start->pieces[0].box.low.y == 63,
                "the same two-block marker follows the raised water surface");
        require(cell(*field, {31, 64, 17}) != blocks::air() && cell(*field, {32, 63, 16}) != blocks::water_source() &&
                cell(*field, {32, 62, 16}) == blocks::water_source(), "only the marker displaces its water");
    }
}
} // namespace
} // namespace circuit::test
