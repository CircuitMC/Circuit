// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/biome_source.hpp"
#include "../../src/server/carvers.hpp"
#include "../../src/server/climate_order.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/spatial_density.hpp"
#include "../support/density_pack.hpp"
#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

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
        for (std::size_t i = 0; i < row.size(); ++i)
            require(row[i] == field->cell({-1, 0}, i), "vertical climate cells match the full column");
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
        for (const ChunkPos pos : {ChunkPos{-2, -1}, ChunkPos{0, 1}}) {
            const auto cells = map.field->column(pos);
            for (std::size_t i = 0; i < cells.size(); ++i)
                require(map.field->cell(pos, i) == cells[i], "checkerboard point matches its signed column");
            bool rejected{};
            try { (void)map.field->cell(pos, cells.size()); } catch (const std::out_of_range&) { rejected = true; }
            require(rejected, "out-of-column point");
        }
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

CIRCUIT_TEST("climate windows retain all eight borders after column cache eviction") {
    test::DensityPack pack;
    pack.files[pack.ridge] = R"({"firstOctave":-3,"amplitudes":[1,0.75]})";
    pack.save();
    const auto router = substitute(channels, R"("depth":0)", R"("depth":{"type":"minecraft:interpolated",
        "argument":{"type":"minecraft:noise","noise":"lab:ridge","xz_scale":0.625,"y_scale":0.25}})");
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        const auto packs = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
        const auto map = server::compile_biomes(b, packs, Json::parse(regions).value(), Json::parse(router).value(),
                                                 41, 8, 8, gameplay::ClimateTies::column).value();
        constexpr int edge = contracts::world_border / 16;
        for (ChunkPos p : {ChunkPos{-1, 0}, ChunkPos{63, 0}, ChunkPos{-1, 0}, ChunkPos{-edge, edge - 1}}) {
            const auto window = map.window(p);
            require(window.size() == 36 * 96, "one quart of padding on all sides");
            for (int z = 0; z < 6; ++z) for (int x = 0; x < 6; ++x) {
                const ChunkPos owner{p.x + (x == 5) - (x == 0), p.z + (z == 5) - (z == 0)};
                if (owner.x < -edge || owner.z >= edge) continue;
                const auto column = map.field->column(owner);
                for (int y = 0; y < 96; ++y)
                    require(window[y * 36 + z * 6 + x] == column[y * 16 + (z + 3) % 4 * 4 + (x + 3) % 4],
                            "the same climate at the same quart");
            }
        }
    }
}

CIRCUIT_TEST("carver sources sample one biome and cache the column tie fallback") {
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        const std::array names{std::string("minecraft:plains")};
        int columns = 0, points = 0;
        server::carving::Program program;
        program.shape = b.world;
        program.definitions.resize(1);
        program.sequences.resize(1);
        program.biomes = gameplay::BiomeField::create(b, 41, names, [&](ChunkPos) {
            ++columns;
            return gameplay::BiomeField::Cells(1536);
        }, gameplay::ClimateTies::column, [&](contracts::BlockPos p) -> std::optional<std::uint8_t> {
            ++points;
            require(p.y == 0 && p.x % 16 == 0 && p.z % 16 == 0, "first quart at sea coordinate zero");
            if (p.x == 0 && p.z == 0) return {};
            return 0;
        }).value();
        gameplay::Terrain::Cells cells(384 * 256);
        program.apply({}, cells);
        require(points == 289 && columns == 1, "a full column only for the tie");
        program.apply({1, 0}, cells);
        require(points == 306 && columns == 1, "only the entering strip is new");
    }
}

CIRCUIT_TEST("End biome sources include the central rim and compare unrounded erosion outside it") {
    constexpr auto definition = R"({"type":"minecraft:the_end"})";
    constexpr std::array<std::string_view, 12> samples{
        "-1", "-0.21875001", "-0.21875", "-0.21874999", "-0.062500001", "-0.0625",
        "-0.062499999", "0", "0.24999999", "0.25", "0.25000001", "1"};
    constexpr std::array slots{1, 1, 2, 2, 2, 3, 3, 3, 3, 3, 4, 4};
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        const auto packs = data::DataPacks::load(b, {}, {}).value();
        const auto sample = [&](const std::string& input) {
            return server::compile_biomes(b, packs, Json::parse(definition).value(), Json::parse(input).value(), 41, 4, 8);
        };
        require(!BiomeSource::parse(b, Json::parse(R"({"type":"minecraft:the_end","scale":1})").value()),
                "source fields cannot override the central radius");
        require(!sample(substitute(channels, R"("erosion":0)", R"("erosion":"lab:missing")")) &&
                !sample(substitute(channels, R"("depth":0)", R"("depth":1)")),
                "reject missing dependencies and unsupported climate fields");
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const auto source = sample(substitute(channels, R"("erosion":0)", std::string{R"("erosion":)"} +
                                                  std::string{samples[i]})).value();
            const auto names = source.field->palette();
            require(names.size() == 5 && names[0] == "minecraft:the_end" && names[1] == "minecraft:small_end_islands" &&
                    names[2] == "minecraft:end_barrens" && names[3] == "minecraft:end_midlands" &&
                    names[4] == "minecraft:end_highlands", "five registered names");
            for (const auto origin : {ChunkPos{64, 0}, ChunkPos{-64, 0}, ChunkPos{0, -64}, ChunkPos{45, 45}})
                require(source.field->column(origin) == gameplay::BiomeField::Cells(1536, 0), "central circle");
            for (const auto edge : {ChunkPos{64, 1}, ChunkPos{-64, 1}, ChunkPos{46, 45}, ChunkPos{250000, 0}})
                require(source.field->column(edge) == gameplay::BiomeField::Cells(1536, slots[i]), "outer erosion");
            const auto window = source.window({64, 0});
            require(window.size() == 96 * 36 && window[0] == 0 && window[1] == slots[i] && window[7] == 0 &&
                    window[10] == 0 && window[11] == slots[i] && window.back() == slots[i],
                    "every halo cell uses its owning column, including diagonal neighbours");
        }
    }
}

CIRCUIT_TEST("End biome windows repeat each island centre at all heights across eviction") {
    for (auto id : releases) {
        auto b = **contracts::BundleRegistry::select_for_simulation(id);
        b.world = b.shape(contracts::DimensionId::the_end);
        const auto packs = data::DataPacks::load(b, {}, {}).value();
        const auto router = substitute(channels, R"("erosion":0)", R"("erosion":{"type":"minecraft:end_islands"})");
        const auto source = server::compile_biomes(b, packs, Json::parse(R"({"type":"minecraft:the_end"})").value(),
                                                   Json::parse(router).value(), 41, 4, 8).value();
        for (const ChunkPos p : {ChunkPos{190, -7}, ChunkPos{254, -7}, ChunkPos{190, -7}}) {
            const auto window = source.window(p);
            for (int z = 0; z < 6; ++z) for (int x = 0; x < 6; ++x) {
                const ChunkPos owner{p.x + (x == 5) - (x == 0), p.z + (z == 5) - (z == 0)};
                const auto slot = source.field->cell(owner, 0);
                require(source.field->column(owner) == gameplay::BiomeField::Cells(1024, slot), "owner column");
                for (int y = 0; y < 64; ++y)
                    require(window[(y * 6 + z) * 6 + x] == slot, "each quart uses its own centre");
            }
        }
    }
}

CIRCUIT_TEST("End biome sources take a vertical sample at the centre of each signed chunk") {
    constexpr std::array points{ChunkPos{190, 0}, ChunkPos{-524, -1}, ChunkPos{250000, 0}, ChunkPos{-250000, 1}};
    // Saved quart layers from both releases, with opposite visit order.
    constexpr std::array<std::uint64_t, 4> expected{0x3f115bff298af4a0ULL, 0x3c1ff30f2ec84f27ULL,
                                                  0x1268fa57075f80e3ULL, 0x51c5a85fcba5d16dULL};
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        test::DensityPack pack;
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})", R"({"type":"minecraft:the_end"})");
        pack.replace(pack.settings, R"("erosion":0)",
                     R"("erosion":{"type":"minecraft:noise","noise":"lab:ridge","xz_scale":1.125,"y_scale":0.75})");
        pack.files["data/lab/worldgen/noise/ridge.json"] = R"({"firstOctave":-3,"amplitudes":[1]})";
        const auto terrain = [&] {
            pack.save();
            auto data = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
            return server::read_spatial_preset(b, data, "lab:hollow", 5566778899LL, true);
        };
        require(!terrain(), "a pack must provide all five definitions");
        for (const auto name : {"the_end", "small_end_islands", "end_barrens", "end_midlands", "end_highlands"})
            pack.files[std::string{"data/minecraft/worldgen/biome/"} + name + ".json"] = pack.files[pack.plains];
        for (bool reverse : {false, true}) {
            const auto field = terrain().value()->biomes();
            for (std::size_t i = 0; i < points.size(); ++i) {
                const auto n = reverse ? points.size() - i - 1 : i;
                const auto row = field->column(points[n]);
                std::uint64_t hash = 14695981039346656037ULL;
                for (std::size_t y = 0; y < row.size(); y += 16) {
                    for (int j = 1; j < 16; ++j) require(row[y] == row[y + j], "uniform horizontal quart layer");
                    hash = (hash ^ row[y]) * 1099511628211ULL;
                }
                require(row.size() == 1536 && hash == expected[n], "same centre sample at each layer");
            }
        }
    }
}

CIRCUIT_TEST("multi-dimension noise presets validate every profile before creating any columns") {
    using contracts::DimensionId;
    using gameplay::BiomeField;
    for (auto game : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        test::DensityPack pack;
        pack.dimensions();
        const auto load = [&] {
            pack.save();
            return data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
        };
        const auto open = [&] { return server::read_spatial_preset(b, load(), "lab:hollow", 7654321, true); };
        require(!server::read_density_preset(b, load(), "lab:hollow") &&
                !server::read_spatial_preset(b, load(), "lab:hollow", 7654321), "reject lossy readers");
        auto terrain = open().value();
        auto nether = terrain->select(DimensionId::the_nether);
        auto end = terrain->select(DimensionId::the_end);
        require(nether && end && terrain->has_dimensions(), "both profiles are present");
        for (auto pos : std::array<ChunkPos, 3>{{{-34, 35}, {8, -2}, {64, 0}}}) {
            const auto surface = terrain->column(pos);
            const auto under = nether->column(pos);
            const auto outer = end->column(pos);
            require(surface.size() == 384 * 256 && under.size() == 256 * 256 && outer.size() == 256 * 256,
                    "each dimension has its own vertical range");
            const auto stone = terrain->palette()[surface[64 * 256]];
            const auto roof = nether->palette()[under.front()];
            const auto island = end->palette()[outer.front()];
            require(!stone.is_air() && !roof.is_air() && !island.is_air() &&
                    stone != roof && stone != island && roof != island, "resolve independent block palettes");
            const auto field = BiomeField::select(terrain->biomes(), DimensionId::the_nether);
            const auto other = BiomeField::select(terrain->biomes(), DimensionId::the_end);
            require(field->palette().size() == 2 && other->palette().size() == 5 &&
                    other->column(pos).size() == 16 * 64 && field->column(pos).size() == 16 * 64 &&
                    terrain->biomes()->column(pos).size() == 24 * 64, "resolve independent quart palettes");
        }
        const auto original = pack.files;
        pack.replace(pack.preset, "minecraft:the_end", "lab:other");
        require(!open(), "unknown level");
        pack.files = original;
        pack.replace(pack.preset, R"("type":"minecraft:the_nether")", R"("type":"minecraft:overworld")");
        require(!open(), "wrong dimension type");
        pack.files = original;
        pack.replace(pack.preset, "lab:end", "lab:hollow");
        require(!open(), "wrong shape for a secondary level");
        pack.files = original;
        pack.replace(pack.preset, "lab:nether", "lab:absent");
        require(!open(), "missing secondary settings");
        pack.files = original;
        pack.replace(pack.preset, "minecraft:overworld", "minecraft:the_nether");
        require(!open(), "missing primary dimension");
    }
}

CIRCUIT_TEST("multi-dimension noise height can stop below the ceiling without truncating saved quart columns") {
    for (auto game : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        test::DensityPack pack;
        pack.dimensions();
        constexpr auto settings = "data/lab/worldgen/noise_settings/nether.json";
        pack.replace(settings, R"("height":256)", R"("height":128)");
        pack.replace(settings, R"("final_density":"lab:shape")", R"("final_density":1)");
        const auto open = [&] {
            pack.save();
            const auto packs = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
            return server::read_spatial_preset(b, packs, "lab:hollow", 5566778899ull, true);
        };
        const auto plan = open().value();
        const auto* below = plan->select(contracts::DimensionId::the_nether);
        const auto cells = below->column({-77, 2});
        require(cells.size() == 256 * 256 &&
                std::all_of(cells.begin(), cells.begin() + 128 * 256, [](auto v) { return v != 0; }) &&
                std::all_of(cells.begin() + 128 * 256, cells.end(), [](auto v) { return v == 0; }) &&
                below->biomes()->column({-77, 2}).size() == 16 * 64, "air above noise and full-height biomes");
        pack.replace(settings, R"("height":128)", R"("height":129)");
        require(!open(), "reject a fractional section");
    }
}

CIRCUIT_TEST("legacy random fields match all three dimension profiles at signed seams") {
    using contracts::DimensionId;
    constexpr std::array<ChunkPos, 6> visits{{{8,-2},{9,-2},{-33,35},{-32,35},{64,1},{-77,2}}};
    constexpr std::array levels{DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end};
    // FNV-1a over all saved section cells, ordered by increasing Y, Z, X.
    // Both releases produced identical material codes for each profile.
    constexpr std::uint64_t expected[]{0x6512979abb69f4c8ULL, 0x7b9e8fd8c6883c21ULL, 0x310b887fea59538bULL};
    for (auto game : releases) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(game, contracts::portal_rules);
        test::DensityPack pack;
        pack.legacy_dimensions();
        const auto open = [&] {
            pack.save();
            auto packs = data::DataPacks::load(bundle, {{}, {pack.root}}, {}).value();
            return server::read_spatial_preset(bundle, packs, "lab:hollow", 411309, true);
        };
        const auto direct = open().value();
        const auto reverse = open().value();
        for (std::size_t i = 0; i < levels.size(); ++i) {
            const auto field = direct->select(levels[i]);
            const auto other = reverse->select(levels[i]);
            std::array<gameplay::Terrain::Cells, visits.size()> saved;
            std::uint64_t digest = 14695981039346656037ULL;
            auto layout = bundle;
            layout.world = bundle.shape(levels[i]);
            constexpr std::array names{"minecraft:stone", "minecraft:netherrack", "minecraft:end_stone"};
            const std::array fill{gameplay::FlatLayer{names[i], 1}};
            const auto base = gameplay::expand_flat_layers(layout, fill).value().front();
            for (std::size_t n = 0; n < visits.size(); ++n) {
                saved[n] = field->column(visits[n]);
                for (auto index : saved[n]) {
                    const auto block = field->palette()[index];
                    const auto value = block.is_air() ? 0 : block == base ? 1 : block == gameplay::blocks::glass() ? 2 : 3;
                    digest = (digest ^ value) * 1099511628211ULL;
                }
            }
            require(digest == expected[i], "legacy terrain matches the saved samples");
            for (auto n = visits.size(); n-- > 0;)
                require(saved[n] == other->column(visits[n]), "opposite load order retains every cell");
        }
        pack.replace(pack.settings, R"("legacy_random_source":true)", R"("legacy_random_source":1)");
        require(!open(), "the random source must be boolean");
    }
}


CIRCUIT_TEST("multi noise lookup preserves declaration order and column history across overlapping index branches") {
    // Repeated entries enclose exactly the same intervals as their three
    // prototypes. Boundaries, offsets and ties must have the same winners
    // with or without a tree, including in neighbouring columns.
    std::string source = regions;
    const auto first = source.find('[') + 1, last = source.rfind(']');
    const auto pattern = source.substr(first, last - first);
    std::string full = pattern;
    for (int i = 1; i < 165; ++i) full += "," + pattern;
    source.replace(first, last - first, full);
    const auto router = Json::parse(substitute(channels, R"("depth":0)",
        R"("depth":{"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":192,"from_value":-2,"to_value":2})")).value();
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        const auto packs = data::DataPacks::load(b, {}, {}).value();
        for (auto policy : {gameplay::ClimateTies::column, gameplay::ClimateTies::declaration}) {
            const auto compile = [&](std::string_view list) {
                return server::compile_biomes(b, packs, Json::parse(list).value(), router, 4321, 4, 8, policy).value();
            };
            const auto linear = compile(regions), indexed = compile(source);
            const ChunkPos pos{-43, 68};
            const auto cells = indexed.field->column(pos);
            for (std::size_t i = 0; i < cells.size(); i += 23)
                require(indexed.field->cell(pos, i) == cells[i] && linear.field->cell(pos, i) == cells[i],
                        "history-sensitive ties agree with both complete climate walks");
            require(linear.field->column(pos) == indexed.field->column(pos) &&
                    linear.window(pos) == indexed.window(pos), "every interior and halo sample");
        }
        const auto too_many = source.substr(0, first) + full + "," + full + "]}";
        require(!BiomeSource::parse(b, Json::parse(too_many).value()), "external list limit remains in effect");
    }
}

CIRCUIT_TEST("multi noise preset references require verified release reports and cannot be shadowed by pack JSON") {
    constexpr auto source = R"({"type":"minecraft:multi_noise","preset":"minecraft:overworld"})";
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        test::DensityPack pack;
        pack.files["data/minecraft/worldgen/multi_noise_biome_source_parameter_list/overworld.json"] =
            R"({"preset":"minecraft:overworld"})";
        pack.save();
        const auto packs = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
        const auto def = Json::parse(source).value();
        require(!packs.biome_parameters(b, "minecraft:overworld") && !BiomeSource::parse(b, def, &packs),
                "external preset names cannot stand in for reports");
        require(!data::DataPacks::load(b, {{}, {}, pack.root}, {}), "no jar supplied for the reports");
    }
    const auto& b = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    const auto* jar = test::official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
    if (!jar) return;
    test::DensityPack invalid;
    invalid.files["biome_parameters/minecraft/overworld.json"] = R"({"biomes":[]})";
    invalid.save();
    const auto bad = data::DataPacks::load(b, {jar, {}, invalid.root}, {});
    require(!bad && bad.error().find("biome report differs") != std::string::npos, "reject a mismatched report");
}

CIRCUIT_TEST("named climate report order is stable for tied centres and partial groups") {
    using server::climate::Bounds;
    using server::climate::report_order;
    // The offset is the seventh coordinate. None of the other six can
    // distinguish the first three points from each other.
    std::array<Bounds, 6> small{};
    small[0].lo[6] = small[0].hi[6] = 10;
    small[1].lo[6] = small[1].hi[6] = 3;
    small[2].lo[6] = small[2].hi[6] = 3;
    small[3].lo[0] = -9;
    small[3].hi[0] = 8;
    small[4].lo[5] = small[4].hi[5] = -2;
    small[5].lo[1] = small[5].hi[1] = 1;
    small[5].lo[2] = small[5].hi[2] = -2;
    require(report_order(small) == std::vector<std::size_t>{3, 4, 1, 2, 5, 0},
            "integer centres and equal radii preserve the input order");

    std::array<Bounds, 37> boxes{};
    for (int i = 0; i < 37; ++i) {
        const int cluster = i / 6;
        boxes[i].lo[4] = boxes[i].hi[4] = (cluster - 6) * 100;
        boxes[i].lo[0] = boxes[i].hi[0] = i % 6;
    }
    // Group along the depth axis first, so the last, incomplete group
    // comes before the other 36. Within each group smaller x comes first.
    std::vector<std::size_t> expected{36};
    for (int group = 5; group >= 0; --group)
        for (int x = 0; x < 6; ++x) expected.push_back(6 * group + x);
    require(report_order(boxes) == expected, "complete groups, remainder and recursion order");
}

CIRCUIT_TEST("v15 keeps per-world precipitation and frozen patches without replacing the biome keys") {
    for (auto id : releases) {
        const auto& b = **contracts::BundleRegistry::select_for_replay(id, contracts::portal_rules);
        test::DensityPack pack;
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})", grid);
        constexpr auto forest = "data/minecraft/worldgen/biome/forest.json";
        constexpr auto desert = "data/minecraft/worldgen/biome/desert.json";
        pack.files[forest] = pack.files[desert] = pack.files[pack.plains];
        pack.replace(desert, R"("has_precipitation":false)", R"("has_precipitation":true)");
        pack.replace(forest, R"("temperature":0.55)", R"("temperature":-0.7,"temperature_modifier":"frozen")");
        const auto read = [&] {
            pack.save();
            const auto packs = data::DataPacks::load(b, {{}, {pack.root}}, {}).value();
            return server::read_spatial_preset(b, packs, "lab:hollow", 41, true);
        };
        const auto terrain = read().value();
        const auto* dry = terrain->weather("minecraft:plains");
        const auto* wet = terrain->weather("minecraft:desert");
        const auto* ice = terrain->weather("minecraft:forest");
        require(dry && !dry->precipitation && wet && wet->precipitation, "explicit climate wins over the biome name");
        require(ice && ice->temperature == -.7f && ice->frozen, "preserve the modifier below minus one half");
        bool cold = false, mild = false;
        for (int x = -512; x <= 512; ++x) {
            cold |= ice->cold(x, 63, 1, 63);
            mild |= !ice->cold(x, 63, 1, 63);
        }
        require(cold && mild && !terrain->weather("minecraft:the_void"), "select the local surface temperature");
        pack.replace(forest, "frozen", "unknown");
        require(!read(), "unrecognized modifier fails before generation");
        pack.replace(forest, "unknown", "none");
        pack.replace(desert, R"("has_precipitation":true)", R"("has_precipitation":1)");
        require(!read(), "precipitation requires a boolean in every selected biome");
    }
}
} // namespace
