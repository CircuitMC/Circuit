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
            return server::compile_biomes(b, packs, Json::parse(def).value(), Json::parse(channels).value(), 41, 4, 8).value().field;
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
        const auto field = sample(regions, router).value().field;
        const auto row = field->column({-1, 0});
        for (int i = 0; i < 1536; ++i) {
            const int y = -64 + i / 16 * 4;
            const int expected = y <= -8 ? 0 : y >= 8 ? 1 : 2;
            require(row[i] == expected, "distance to intervals includes the extra offset coordinate");
        }
        require(!sample(grid, router), "a checkerboard cannot silently ignore extra routing");
        const auto penalty = substitute(regions, "0.125", "0.5");
        require(sample(penalty, channels).value().field->column({0, 0}).front() == 0, "a tie chooses the first point");
        const auto swapped = [](std::string value) {
            auto key = substitute(value, R"("depth")", R"("temp")");
            key = substitute(key, R"("humidity")", R"("depth")");
            return substitute(key, R"("temp")", R"("humidity")");
        };
        require(sample(swapped(regions), substitute(channels, R"("vegetation":0)", R"("vegetation":-0.75)"))
                    .value().field->column({0, 0}).front() == 0, "vegetation drives humidity");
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
        const auto mixed = select().value();
        const auto east = mixed->column({0, 0});
        const auto west = mixed->column({-1, 0});
        require(std::ranges::find(east, 2) != east.end() && std::ranges::find(west, 1) != west.end(),
                "the material boundary crosses the raw checkerboard in both directions");
        require(mixed->column({0, 0}) == east && mixed->column({-1, 0}) == west,
                "neither column depends on the previous paint");
        pack.replace(pack.settings, R"(["minecraft:desert"])", R"(["minecraft:plains","minecraft:desert"])");
        require(select().value()->column({-1, -1}).front() == 2, "the same material applies on both sides");
    }
}

CIRCUIT_TEST("biome windows include the exact outer quart from each of eight neighbours") {
    const auto expr = Json::parse(R"({"type":"minecraft:interpolated","argument":{
        "type":"minecraft:noise","noise":"lab:value","xz_scale":0.625,"y_scale":0.25}})").value();
    const server::SpatialDensity::Definitions noises{{"lab:value", R"({"firstOctave":-3,"amplitudes":[1,0.75]})"}};
    for (int w : {4, 8, 16}) {
        auto f = server::SpatialDensity::compile(expr, {}, noises, -641, {-64, 384}, w, 8).value();
        for (ChunkPos p : {ChunkPos{-1, 0}, ChunkPos{256, -128}}) {
            const auto window = f.quart_window(p);
            require(window.size() == 96 * 36, "one quart of overlap, no vertical padding");
            for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) {
                const auto neighbour = f.quart_column({p.x + dx, p.z + dz});
                for (int z = 0; z < 4; ++z) for (int x = 0; x < 4; ++x) {
                    const int u = dx * 4 + x + 1, v = dz * 4 + z + 1;
                    if (u < 0 || u >= 6 || v < 0 || v >= 6) continue;
                    for (int y = 0; y < 96; ++y)
                        require(window[36 * y + 6 * v + u] == neighbour[16 * y + 4 * z + x],
                                "a neighbouring sample must not move the interpolation lattice");
                }
            }
        }
        constexpr int edge = contracts::world_border / 16;
        require(f.quart_window({-edge, edge - 1}).size() == 3456, "no extra chunk requested over the border");
    }
}

CIRCUIT_TEST("the spatial biome window agrees with checkerboard cells across both negative edges") {
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        const auto packs = data::DataPacks::load(b, {}, {}).value();
        auto map = server::compile_biomes(b, packs, Json::parse(grid).value(), Json::parse(channels).value(), 0, 4, 8).value();
        const auto row = map.window({0, 0});
        require(row.size() == 3456 && row[0] == 1 && row[1] == 2 && row[6] == 2 && row[7] == 0 &&
                row[0] == map.field->column({-1, -1})[15] && row.back() == map.field->column({1, 1}).back(),
                "northwest, north, west, centre and southeast");
        bool rejected{};
        try { (void)map.window({INT32_MIN, 0}); } catch (const std::out_of_range&) { rejected = true; }
        require(rejected, "a window cannot address an invalid centre");
    }
}

CIRCUIT_TEST("climate ties follow the preceding region in a column and its own window borders") {
    constexpr auto source = R"({"type":"minecraft:multi_noise","biomes":[
        {"biome":"minecraft:plains","parameters":{"temperature":-1,"humidity":0,"continentalness":0,
            "erosion":0,"depth":0,"weirdness":0,"offset":0}},
        {"biome":"minecraft:desert","parameters":{"temperature":1,"humidity":0,"continentalness":0,
            "erosion":0,"depth":0,"weirdness":0,"offset":0}}]})";
    constexpr auto gradient = R"("temperature":{"type":"minecraft:y_clamped_gradient",
        "from_y":-48,"to_y":48,"from_value":-1,"to_value":1})";
    constexpr auto falling = R"("temperature":{"type":"minecraft:y_clamped_gradient",
        "from_y":-40,"to_y":56,"from_value":1,"to_value":-1})";
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        const auto packs = data::DataPacks::load(b, {}, {}).value();
        const auto compile = [&](std::string_view expr, gameplay::ClimateTies ties = gameplay::ClimateTies::column) {
            const auto router = substitute(channels, R"("temperature":0)", expr);
            return server::compile_biomes(b, packs, Json::parse(source).value(), Json::parse(router).value(),
                                          41, 4, 8, ties).value();
        };
        const auto rising = compile(gradient);
        const auto legacy = compile(gradient, gameplay::ClimateTies::declaration);
        require(rising.field->climate_ties() == gameplay::ClimateTies::column &&
                legacy.field->climate_ties() == gameplay::ClimateTies::declaration, "retain the sampler version");
        const auto first = rising.field->column({-513, 459});
        for (ChunkPos pos : {ChunkPos{257, 5}, ChunkPos{-512, 460}, ChunkPos{-513, 459}}) {
            const auto now = rising.field->column(pos), old = legacy.field->column(pos);
            const auto halo = rising.window(pos);
            require(now == first && now.size() == 1536 && halo.size() == 3456, "no state between requests");
            for (int y = 0; y < 96; ++y) for (int z = 0; z < 6; ++z) for (int x = 0; x < 6; ++x) {
                const int ix = (x + 3) % 4, iz = (z + 3) % 4, i = y * 16 + iz * 4 + ix;
                const bool desert = y > 16 || (y == 16 && ix != 0);
                require(now[i] == desert && halo[y * 36 + z * 6 + x] == desert,
                        "at Y=0 only the first four samples inherit plains from the section below");
                require(old[i] == (y > 16), "legacy files use the first declaration for the full tied layer");
            }
        }
        const auto descending = compile(falling).field->column({-1, -1});
        for (int i = 0; i < 1536; ++i)
            require(descending[i] == (i / 16 <= 18), "tie within a section keeps the preceding positive sample");
        const auto all = compile(R"("temperature":0)").field->column({-1, 0});
        require(std::ranges::all_of(all, [](int n) { return n == 0; }), "a leading tie has no shared history");
    }
}
} // namespace
