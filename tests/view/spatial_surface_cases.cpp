// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/surface_column.hpp"
#include "../../src/server/biome_source.hpp"
#include <stdexcept>
#include "../../src/server/density_preset.hpp"
#include "../support/check.hpp"
#include "../support/density_pack.hpp"
#include <array>
#include <algorithm>
#include <limits>

namespace {
using namespace circuit;
using server::SpatialSurface;
using test::require;

const std::string obsidian = R"({"type":"minecraft:block","result_state":{"Name":"minecraft:obsidian"}})";
const std::string glass = R"({"type":"minecraft:block","result_state":{"Name":"minecraft:glass"}})";
auto plan(const std::string& rule, const SpatialSurface::Definitions& noises = {}) {
    const auto& game = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    return SpatialSurface::compile(game, auth::Json::parse(rule).value(), "minecraft:stone", 17, noises);
}

std::string condition(const std::string& test, const std::string& block) {
    return R"({"type":"minecraft:condition","if_true":)" + test + R"(,"then_run":)" + block + "}";
}

std::string noise(std::string range) {
    return R"({"type":"minecraft:noise_threshold","noise":"lab:grains",)" + range + "}";
}

CIRCUIT_TEST("spatial surface rules measure variable runs before painting floors and ceilings") {
    const auto floor = R"({"type":"minecraft:stone_depth","surface_type":"floor","offset":0,
                           "add_surface_depth":false,"secondary_depth_range":0})";
    const auto bottom = R"({"type":"minecraft:stone_depth","surface_type":"ceiling","offset":1,
                            "add_surface_depth":false,"secondary_depth_range":0})";
    const auto rules = plan(R"({"type":"minecraft:sequence","sequence":[)" + condition(floor, glass) + "," +
                            condition(bottom, obsidian) + "]}").value();
    const auto names = rules.materials();
    require(!rules.uses_noise() && names.size() == 3 && names[0] == "minecraft:stone" &&
            names[1] == "minecraft:glass" && names[2] == "minecraft:obsidian", "stable palette order");
    std::vector<double> density(384 * 256, -1.);
    for (int i = 0; i < 256; ++i) {
        for (int y = 0; y <= i; ++y) density[y * 256 + i] = 1;
        density[379 * 256 + i] = 1;
    }
    const auto out = rules.paint({1, -3}, density);
    for (int i = 0; i < 256; ++i) {
        for (int y = 0; y < 384; ++y) {
            const auto expected = y == 379 || y == i ? 2 : y > i ? 0 : y < 2 ? 3 : 1;
            require(out[y * 256 + i] == expected, "one-cell bridges follow the first matching branch");
        }
    }
}

CIRCUIT_TEST("spatial surface noise thresholds are inclusive and a failed nested choice falls through") {
    const SpatialSurface::Definitions quiet{{"lab:grains", R"({"firstOctave":-3,"amplitudes":[0]})"}};
    const auto equal = noise(R"("min_threshold":0,"max_threshold":0)");
    const auto other = noise(R"("min_threshold":0.25,"max_threshold":1)");
    const auto first = condition(equal, condition(other, obsidian));
    const auto rules = plan(R"({"type":"minecraft:sequence","sequence":[)" + first + "," +
                            condition(equal, glass) + "]}",
                            quiet).value();
    std::vector<double> density(384 * 256, 1.);
    const auto out = rules.paint({-1, -1}, density);
    require(rules.uses_noise() && std::ranges::all_of(out, [](auto i) { return i == 3; }), "zero noise matches both bounds");
}

CIRCUIT_TEST("spatial surfaces reject bad noise resources and nonfinite inputs before accepting a partial result") {
    const auto band = condition(noise(R"("min_threshold":0,"max_threshold":0.1)"), glass);
    require(!plan(band) && !plan(band, {{"lab:grains", "!"}}), "missing or invalid definition");
    const SpatialSurface::Definitions quiet{{"lab:grains", R"({"firstOctave":-3,"amplitudes":[0]})"}};
    require(!plan(condition(noise(R"("min_threshold":0,"max_threshold":-1)"), glass), quiet), "inverted interval");
    require(!plan(condition(noise(R"("min_threshold":0,"max_threshold":1,"extra":0)"), glass), quiet),
            "unrecognized option");
    const auto rules = plan(band, quiet).value();
    for (int i = 0; i < 3; ++i) {
        std::vector<double> density(384 * 256);
        if (i == 0) density.pop_back();
        if (i == 1) density.back() = std::numeric_limits<double>::infinity();
        bool rejected{};
        try { (void)rules.paint({i == 2 ? INT32_MIN : 0, 0}, density); }
        catch (const std::logic_error&) { rejected = true; }
        require(rejected, "wrong volume, invalid last sample or invalid position");
    }
}

CIRCUIT_TEST("spatial surface selection reproduces the observed dry arches in either traversal order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(version);
        test::DensityPack pack;
        pack.strata();
        pack.save();
        const auto packs = data::DataPacks::load(bundle, {{}, {pack.root}}, {}).value();
        require(!server::read_density_preset(bundle, packs, "lab:hollow"), "never collapse a spatial field to layers");
        const auto terrain = server::read_spatial_preset(bundle, packs, "lab:hollow",
                                                         static_cast<std::uint64_t>(-1840961412)).value();
        std::array<contracts::ChunkPos, 10> targets{{
            {-1, -1}, {-1, 0}, {0, -1}, {0, 0}, {1, 0}, {255, 0}, {256, 0}, {256, -1}, {-515, 457}, {-514, 457}}};
        if (bundle.data_version == 4440) std::ranges::reverse(targets);
        std::array<int, 7> counts{};
        for (auto p : targets) {
            const auto cells = terrain->column(p);
            for (auto m : cells) ++counts.at(m);
            if (p == contracts::ChunkPos{}) {
                const auto at = [&](int x, int y, int z) { return cells.at(((y + 64) * 16 + z) * 16 + x); };
                require(at(14, 116, 0) == 2 && at(14, 116, 2) == 4 && at(0, 147, 0) == 3,
                        "thresholds split nearby stacks and preserve a high granite island");
                require(at(0, 112, 0) == 1 && at(0, 113, 0) == 0 && at(0, 120, 0) == 5 && at(0, 123, 0) == 1,
                        "three ceiling layers above a cave, independent of the solid run below it");
            }
        }
        require(counts == std::array{487862, 434837, 2117, 694, 1189, 12821, 43520},
                "counts of air, stone, obsidian, granite, sandstone, diorite and andesite");
    }
}

CIRCUIT_TEST("noise in a surface condition alone prevents a height profile from sharing a single column") {
    const auto& bundle = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    test::DensityPack pack;
    pack.strata();
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":100,"to_y":102,
                                "from_value":1,"to_value":-1})";
    pack.save();
    const auto packs = data::DataPacks::load(bundle, {{}, {pack.root}}, {}).value();
    require(!server::read_density_preset(bundle, packs, "lab:hollow"), "spatial material lookup needs column coordinates");
    const auto terrain = server::read_spatial_preset(bundle, packs, "lab:hollow", 51).value();
    const auto first = terrain->column({5, -9});
    require(terrain->column({6, -9}) != first && terrain->column({5, -9}) == first,
            "the surface field varies even when the shape is constant");
}

CIRCUIT_TEST("biome surfaces consult one complete window only for a position dependent predicate") {
    using gameplay::BiomeField;
    const auto& b = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    const std::array names{std::string("minecraft:plains"), std::string("minecraft:desert")};
    const auto source = BiomeField::create(b, 17, names,
        [](contracts::ChunkPos) { return BiomeField::Cells(1536); }).value();
    const auto desert = R"({"type":"minecraft:biome","biome_is":["minecraft:desert"]})";
    const auto all = R"({"type":"minecraft:biome","biome_is":["minecraft:desert","minecraft:plains"]})";
    const auto outside = std::string(R"({"type":"minecraft:not","invert":)") + desert + "}";
    int calls{};
    server::BiomeMap map{source, [&](contracts::ChunkPos) {
        ++calls;
        BiomeField::Cells lattice(3456);
        std::fill(lattice.begin() + 1728, lattice.end(), 1);
        return lattice;
    }};
    const auto compile = [&](const std::string& test, int seed = 17) {
        return SpatialSurface::compile(b, auth::Json::parse(condition(test, obsidian)).value(),
                                       "minecraft:stone", seed, {}, &map);
    };
    const std::vector<double> solid(98304, 1.);
    const contracts::ChunkPos pos{-1, -1};
    auto common = compile(all).value().paint(pos, solid);
    require(calls == 0 && std::ranges::all_of(common, [](int slot) { return slot == 2; }),
            "a uniform result needs no neighbour reads");
    const auto warm = compile(desert).value().paint(pos, solid);
    const auto cold = compile(outside).value().paint(pos, solid);
    require(calls == 2 && warm.front() == 1 && warm.back() == 2, "one window per column independent of height");
    for (std::size_t i = 0; i < solid.size(); ++i)
        require(warm[i] + cold[i] == 3, "not must negate the selected block and leave all other decisions intact");
    require(!compile(desert, 18), "reject a different seed");
    map.window = {};
    require(!compile(desert), "reject an unavailable neighbourhood");
    map.window = [](contracts::ChunkPos) { return BiomeField::Cells(3456, 2); };
    bool bad{};
    try { (void)compile(desert).value().paint(pos, solid); }
    catch (const std::invalid_argument&) { bad = true; }
    require(bad, "a broken sampler cannot index the local palette");
}

CIRCUIT_TEST("a global sea splits water and lava at minus 54 without painting solid density") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **contracts::BundleRegistry::select_for_simulation(id);
        const auto empty = auth::Json::parse(R"({"type":"minecraft:sequence","sequence":[]})").value();
        const auto surface = [&](int level, bool lava = false) {
            return SpatialSurface::compile(b, empty, "minecraft:stone", -1, {}, nullptr, SpatialSurface::Sea{level, lava});
        };
        require(!surface(-65) && !surface(321), "the level is bounded by the overworld shape");
        const auto water = surface(63).value();
        const auto materials = water.materials();
        require(materials.size() == 3 && materials[1] == "minecraft:lava" && materials[2] == "minecraft:water",
                "reserve the two liquid source entries after stone");
        std::vector<double> density(98304);
        density[0] = density[127 * 256 + 1] = 1.;
        const auto sea = water.paint({-1, 0}, density);
        require(sea[0] == 1 && sea[1] == 2 && sea[9 * 256] == 2 && sea[10 * 256] == 3 &&
                sea[126 * 256] == 3 && sea[127 * 256] == 0 && sea[127 * 256 + 1] == 1,
                "sea level and the lower separator are exclusive and solids win");
        const auto shallow = surface(-61).value();
        require(shallow.materials().size() == 2 && shallow.paint({}, density)[3 * 256] == 0,
                "do not extend lava above a low sea");
        const auto hot = surface(32, true).value();
        require(hot.materials().size() == 2 && hot.paint({}, density)[95 * 256] == 2,
                "a lava default uses only one fluid in the palette");
    }
}

CIRCUIT_TEST("water surface predicates track the original water line through the stone column") {
    const auto& b = **contracts::BundleRegistry::select_for_simulation("java-1.21.4");
    const auto paint = [&](bool depth) {
        const std::string rule = condition(std::string(R"({"type":"minecraft:water","offset":-4,)")
            + R"("surface_depth_multiplier":0,"add_stone_depth":)" + (depth ? "true}" : "false}"), obsidian);
        const auto surface = SpatialSurface::compile(b, auth::Json::parse(rule).value(), "minecraft:stone", 41, {},
                                                    nullptr, SpatialSurface::Sea{63, false}).value();
        std::vector<double> density(98304, -1.);
        for (int y = 0; y < 125; ++y) {
            density[y * 256] = 1.;
            density[y * 256 + 1] = 1.;
        }
        for (int y = 125; y < 130; ++y) density[y * 256 + 1] = 1.;
        return surface.paint({}, density);
    };
    const auto floor = paint(false), stack = paint(true);
    require(floor[122 * 256] == 1 && floor[123 * 256] == 2 && floor[124 * 256] == 2 &&
            floor[125 * 256] == 4 && floor[127 * 256] == 0, "only two submerged layers meet the threshold");
    require(floor[1] == 2 && stack[0] == 2 && stack[125 * 256] == 4, "dry rock passes and depth can include the whole run");
}
} // namespace
