// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/biome_source.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/spatial_density.hpp"
#include "../support/density_pack.hpp"
#include <algorithm>
#include <array>
#include <string_view>

namespace {
using namespace circuit;
using test::require;
using server::BiomeSource;
using auth::Json;
using contracts::ChunkPos;
constexpr auto releases = {"java-1.21.4", "java-1.21.8"};
constexpr auto channels = R"({"temperature":0,"vegetation":0,"continents":0,"erosion":0,"depth":0,"ridges":0})";
constexpr auto grid = R"({"type":"minecraft:checkerboard","biomes":["minecraft:plains","minecraft:desert","minecraft:forest"]})";
constexpr auto regions = R"({"type":"minecraft:multi_noise","biomes":[
    {"biome":"minecraft:forest","parameters":{"temperature":0,"humidity":0,"continentalness":0,
        "erosion":0,"depth":[-1,-0.25],"weirdness":0,"offset":0}},
    {"biome":"minecraft:desert","parameters":{"temperature":0,"humidity":0,"continentalness":0,
        "erosion":0,"depth":[0.25,1],"weirdness":0,"offset":0}},
    {"biome":"minecraft:plains","parameters":{"temperature":0,"humidity":0,"continentalness":0,
        "erosion":0,"depth":0,"weirdness":0,"offset":0.125}}]})";

std::string substitute(std::string s, std::string_view from, std::string_view to) {
    const auto pos = s.find(from);
    require(pos != s.npos, "locate the test field");
    return s.replace(pos, from.size(), to);
}

CIRCUIT_TEST("checkerboard sources wrap negative indices across square and region boundaries") {
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        const auto packs = data::DataPacks::load(b, {}, {}).value();
        const auto sample = [&](const std::string& def) {
            return server::compile_biomes(b, packs, Json::parse(def).value(), Json::parse(channels).value(), 41, 4, 8).value();
        };
        const auto field = sample(grid);
        constexpr std::array cases{ChunkPos{-33, -4}, ChunkPos{-32, -4}, ChunkPos{-1, 0}, ChunkPos{0, 0},
                                   ChunkPos{3, 3}, ChunkPos{4, 4}, ChunkPos{31, 0}, ChunkPos{32, 0}};
        constexpr std::array expected{2, 0, 2, 0, 0, 2, 1, 2};
        for (int pass : {0, 1}) for (std::size_t i = 0; i < cases.size(); ++i) {
            const auto slot = pass ? cases.size() - 1 - i : i;
            const auto row = field->column(cases[slot]);
            require(row.size() == 1536 && std::ranges::all_of(row, [&](int n) { return n == expected[slot]; }),
                    "all sections must use the same square in either traversal");
        }
        const auto small = sample(substitute(grid, "{", R"({"scale":0,)"));
        require(small->column({1, 0})[0] == 1 && small->column({-1, -1})[0] == 1, "one square per chunk");
        const auto repeated = sample(substitute(grid, "minecraft:forest", "minecraft:plains"));
        require(repeated->palette().size() == 2 && repeated->column({8, 0})[0] == 0 &&
                repeated->column({12, 0})[0] == 0 && repeated->column({16, 0})[0] == 1, "duplicate slots change the pattern");
    }
}

CIRCUIT_TEST("multi noise biome intervals observe all four vertical quart cells, offsets and named axes") {
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        test::DensityPack pack;
        pack.files[pack.gradient] =
            R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":64,"from_value":-1,"to_value":1})";
        pack.save();
        const auto packs = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
        const auto router = substitute(channels, R"("depth":0)", R"("depth":"lab:y")");
        const auto sample = [&](std::string_view source, std::string_view input) {
            return server::compile_biomes(b, packs, Json::parse(source).value(), Json::parse(input).value(), 41, 4, 8);
        };
        const auto field = sample(regions, router).value();
        const auto row = field->column({-1, 0});
        for (int i = 0; i < 1536; ++i) {
            const int y = -64 + i / 16 * 4;
            const int expected = y <= -8 ? 0 : y >= 8 ? 1 : 2;
            require(row[i] == expected, "distance to intervals includes the extra offset coordinate");
        }
        require(!sample(grid, router), "a checkerboard cannot silently ignore extra routing");
        const auto penalty = substitute(regions, "0.125", "0.5");
        require(sample(penalty, channels).value()->column({0, 0}).front() == 0, "a tie chooses the first point");
        const auto swapped = [](std::string value) {
            auto key = substitute(value, R"("depth")", R"("temp")");
            key = substitute(key, R"("humidity")", R"("depth")");
            return substitute(key, R"("temp")", R"("humidity")");
        };
        require(sample(swapped(regions), substitute(channels, R"("vegetation":0)", R"("vegetation":-0.75)"))
                    .value()->column({0, 0}).front() == 0, "vegetation drives humidity");
    }
}

CIRCUIT_TEST("quart density evaluation agrees with full-resolution lattice corners including interpolated noise") {
    const auto expr = Json::parse(R"({"type":"minecraft:interpolated","argument":{
        "type":"minecraft:noise","noise":"lab:climate","xz_scale":1,"y_scale":0.75}})").value();
    const server::SpatialDensity::Definitions noises{{"lab:climate", R"({"firstOctave":-4,"amplitudes":[1,0.5]})"}};
    for (auto width : {4, 8, 16}) {
        auto field = server::SpatialDensity::compile(expr, {}, noises, -1, {-64, 384}, width, 8).value();
        for (ChunkPos pos : {ChunkPos{-1, 0}, ChunkPos{0, -1}}) {
            const auto dense = field.column(pos), cells = field.quart_column(pos);
            require(cells.size() == 1536, "quarter-resolution height");
            for (int y = 0; y < 96; ++y) for (int z = 0; z < 4; ++z) for (int x = 0; x < 4; ++x)
                require(cells[y * 16 + z * 4 + x] == dense[y * 1024 + z * 64 + x * 4], "same lattice values");
        }
    }
}

CIRCUIT_TEST("biome source decoding refuses invalid lists, duplicate keys and malformed parameter boxes") {
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        for (const auto& bad : {substitute(grid, "{", R"({"scale":-1,)"), substitute(grid, "{", R"({"scale":63,)"),
                substitute(grid, "{", R"({"scale":2.5,)"), substitute(grid, "minecraft:forest", "minecraft:missing"),
                substitute(grid, "{", R"({"biomes":[],)"), substitute(grid, "{", R"({"other":1,)"),
                substitute(regions, "[-1,-0.25]", "[0,-1]"), substitute(regions, "[-1,-0.25]", "[-1,-0.5,1]"),
                substitute(regions, "0.125", "-0.125"), substitute(regions, "weirdness", "offset"),
                substitute(regions, "[-1,-0.25]", "2.1"), substitute(regions, "minecraft:desert", "lab:desert")})
            require(!BiomeSource::parse(b, Json::parse(bad).value()), "reject an ambiguous biome definition");
    }
}

CIRCUIT_TEST("custom biome profiles require a capable reader and validate every reachable definition") {
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        test::DensityPack pack;
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})", grid);
        const auto load = [&] {
            pack.save();
            return data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
        };
        const auto selected = [&] { return server::read_spatial_preset(b, load(), "lab:hollow", 41, true); };
        require(!selected(), "missing second and third profiles");
        constexpr auto forest = "data/minecraft/worldgen/biome/forest.json";
        pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files[pack.plains];
        pack.files[forest] = pack.files[pack.plains];
        require(!server::read_density_preset(b, load(), "lab:hollow") &&
                !server::read_spatial_preset(b, load(), "lab:hollow", 41), "an old reader cannot flatten the grid");
        const auto field = selected().value();
        require(field->biomes() && field->biomes()->column({-1, 0}).front() == 2 &&
                field->biomes()->column({0, 0}).front() == 0, "the palette is coupled to the same preset");
        require(field->column({0, 0}) == field->column({-1, 0}), "the climate field does not replace solid terrain");
        pack.replace(forest, R"("has_precipitation":false)", R"("has_precipitation":true)");
        require(!selected(), "validate an unsampled biome on open");
        pack.files[forest] = pack.files[pack.plains];
        pack.replace(pack.preset, grid, regions);
        pack.replace(pack.settings, R"("depth":0)", R"("depth":"lab:y")");
        const auto climate = selected().value();
        const auto cells = climate->biomes()->column({0, -1});
        require(cells.front() == 0 && cells[16 * 16] == 2 && cells.back() == 1, "read negative, zero and positive depths");
        pack.replace(pack.settings, R"("depth":"lab:y")", R"("depth":"lab:missing")");
        require(!selected(), "a missing climate dependency cannot become zero");
    }
}

CIRCUIT_TEST("spatial biome rules cannot apply plains to a different preset or guess at a mixed boundary") {
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        test::DensityPack pack;
        pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files[pack.plains];
        pack.replace(pack.settings, R"({"type":"minecraft:sequence","sequence":[]})",
                     R"({"type":"minecraft:condition","if_true":{"type":"minecraft:biome","biome_is":["minecraft:desert"]},
                         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:sandstone"}}})");
        pack.replace(pack.preset, "minecraft:plains", "minecraft:desert");
        const auto select = [&] {
            pack.save();
            const auto packs = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
            return server::read_spatial_preset(b, packs, "lab:hollow", 41, true);
        };
        const auto only = select().value();
        require(only->column({0, 0}).front() == 2, "the desert uses sandstone");
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:desert"})",
                     R"({"type":"minecraft:checkerboard","biomes":["minecraft:plains","minecraft:desert"]})");
        require(!select(), "a mixed transition needs more than the raw quart coordinates");
        pack.replace(pack.settings, R"(["minecraft:desert"])", R"(["minecraft:plains","minecraft:desert"])");
        require(select().value()->column({-1, -1}).front() == 2, "the same material applies on both sides");
    }
}
} // namespace
