// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/aquifer.hpp"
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

CIRCUIT_TEST("vertical gradient transitions use a stable per-block field across columns and anchors") {
    const auto gate = [](std::string name, int low, int high) {
        return std::string(R"({"type":"minecraft:vertical_gradient","random_name":")") + name +
               R"(","true_at_and_below":{"above_bottom":)" + std::to_string(low + 64) +
               R"(},"false_at_and_above":{"below_top":)" + std::to_string(319 - high) + "}}";
    };
    const auto input = condition(gate("lab:band", -16, 48), glass);
    const auto rules = plan(input).value();
    require(rules.uses_noise(), "the height-only fast path must not flatten a transition");
    const std::vector<double> solid(384 * 256, 1.);
    const auto left = rules.paint({-515, 457}, solid);
    const auto right = rules.paint({-514, 457}, solid);
    require(left != right && left == rules.paint({-515, 457}, solid), "absolute sampling across signed overflow");
    for (std::size_t i = 0; i != 256; ++i)
        require(left[(64 - 16) * 256 + i] == 2 && left[(64 + 48) * 256 + i] == 1, "inclusive anchors");
    const auto repeated = plan(condition(gate("lab:band", -16, 48), input)).value();
    require(left == repeated.paint({-515, 457}, solid), "reusing the same name repeats a draw");
    const auto other = plan(condition(gate("lab:other", -16, 48), glass)).value();
    require(left != other.paint({-515, 457}, solid), "independent names");
    require(!plan(condition(gate("../invalid", 0, 8), glass)) && !plan(condition(gate("lab:band", 0, 0), glass)),
            "reject unsupported fields before painting");
    const auto short_name = plan(condition(gate("bedrock_floor", 0, 12), glass)).value();
    const auto full_name = plan(condition(gate("minecraft:bedrock_floor", 0, 12), glass)).value();
    require(short_name.paint({256, -1}, solid) == full_name.paint({256, -1}, solid), "default namespace");
}

CIRCUIT_TEST("vertical gradient seam preserves the observed transition on both releases") {
    // Two rows at Y=-58, from adjacent chunks in an isolated custom pack.
    // Bit zero is the north-west block and X increases first.
    const auto rule = condition(R"({"type":"minecraft:vertical_gradient","random_name":"lab:base",
                                  "true_at_and_below":{"above_bottom":0},
                                  "false_at_and_above":{"above_bottom":13}})", obsidian);
    const std::vector<double> solid(384 * 256, 1.);
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& game = **contracts::BundleRegistry::select_for_simulation(version);
        auto surface = SpatialSurface::compile(game, auth::Json::parse(rule).value(),
                                               "minecraft:stone", -3901258847114LL, {}).value();
        const auto mask = [&](int chunk) {
            const auto cells = surface.paint({chunk, 457}, solid);
            std::uint32_t out{};
            for (int i = 0; i < 32; ++i)
                if (cells[6 * 256 + i] == 2) out |= std::uint32_t{1} << i;
            return out;
        };
        require(mask(-514) == 0x2586ddd5U && mask(-515) == 0xd05fa717U, "two saved seam rows");
    }
}

CIRCUIT_TEST("spatial surface depth uses only the explicit primary and secondary noise resources it needs") {
    const auto quiet = R"({"firstOctave":-3,"amplitudes":[0]})";
    const SpatialSurface::Definitions both{{"minecraft:surface", quiet}, {"minecraft:surface_secondary", quiet}};
    const auto rule = [](std::string side, bool primary, int range) {
        return condition(R"({"type":"minecraft:stone_depth","surface_type":")" + side +
                         R"(","offset":0,"add_surface_depth":)" + (primary ? "true" : "false") +
                         R"(,"secondary_depth_range":)" + std::to_string(range) + "}", glass);
    };
    require(!plan(rule("floor", true, 0)) && !plan(rule("ceiling", false, 7)), "do not substitute built-in data");
    const auto upper = plan(rule("floor", true, 0), {{"minecraft:surface", quiet}}).value();
    const auto lower = plan(rule("ceiling", false, 7), {{"minecraft:surface_secondary", quiet}}).value();
    const auto deep = plan(rule("floor", true, 7), both).value();
    require(upper.uses_noise() && lower.uses_noise() && deep.uses_noise(), "noise-bearing conditions");
    std::vector<double> density(384 * 256, -1.);
    for (int y = 1; y <= 16; ++y)
        std::fill_n(density.begin() + y * 256, 256, 1.);
    const auto a = upper.paint({-1, -1}, density);
    const auto b = lower.paint({-1, -1}, density);
    const auto c = deep.paint({-1, -1}, density);
    for (int y = 1; y <= 16; ++y) {
        const auto i = y * 256 + 27;
        require(a[i] == (y >= 13 ? 2 : 1), "one plus three surface layers");
        require(b[i] == (y <= 4 ? 2 : 1), "fractional secondary thickness truncates");
        require(c[i] == (y >= 10 ? 2 : 1), "primary and secondary stack");
    }
    const auto anchor = [&](int k) {
        return plan(condition(R"({"type":"minecraft:y_above","anchor":{"absolute":-52},)" +
                              std::string(R"("add_stone_depth":false,"surface_depth_multiplier":)") +
                              std::to_string(k) + "}", glass), both);
    };
    require(!anchor(21) && !anchor(-21), "multipliers are bounded before painting");
    const auto e = anchor(-2).value().paint({-1, -1}, density);
    require(e[5 * 256] == 1 && e[6 * 256] == 2, "signed surface offset");
}

CIRCUIT_TEST("spatial surface depth truncates a negative fractional layer before applying the signed multiplier") {
    const SpatialSurface::Definitions strong{{"minecraft:surface", R"({"firstOctave":-3,"amplitudes":[3.5,0,0.0625]})"}};
    const auto test = R"({"type":"minecraft:y_above","anchor":{"absolute":-9},
                          "surface_depth_multiplier":-3,"add_stone_depth":false})";
    const auto rule = auth::Json::parse(condition(test, glass)).value();
    const std::vector<double> solid(384 * 256, 1.);
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& game = **contracts::BundleRegistry::select_for_simulation(version);
        auto surface = SpatialSurface::compile(game, rule, "minecraft:stone", 391664407277883LL, strong).value();
        const auto cells = surface.paint({-1, -1}, solid);
        // Observed transition at absolute (-16,-9,-16). Flooring the
        // intermediate depth would move this surface up by three blocks.
        require(cells[54 * 256] == 1 && cells[55 * 256] == 2, "the first qualifying block is Y=-9");
    }
}

CIRCUIT_TEST("spatial surface slopes use oriented faces and clamp each side to the same chunk") {
    const auto rule = condition(R"({"type":"minecraft:steep"})", obsidian);
    const auto cliff = plan(rule).value();
    std::vector<double> density(384 * 256, -1.);
    for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x) {
            int thickness = 30;
            if (x == 0) thickness += 4;
            if (x == 4) thickness += 3;
            if (x == 8) thickness += 4;
            if (z == 10) thickness += 4;
            if (z == 15) thickness += 4;
            for (int y = 0; y < thickness; ++y) density[y * 256 + z * 16 + x] = 1.;
        }
    const auto cells = cliff.paint({-1, 8}, density);
    require(cells[0] == 2 && cells[1] == 2 && cells[2] == 1 && cells[5] == 1, "four-high edge and three-high ledge");
    require(cells[7] == 1 && cells[8] == 1 && cells[9] == 2, "east-facing descent");
    require(cells[9 * 16 + 2] == 2 && cells[11 * 16 + 2] == 1, "north-facing descent");
    require(cells[15 * 16 + 15] == 2 && cells[29 * 256 + 15 * 16 + 15] == 2,
            "the last corner shares its result across the entire run");
    require(cells == cliff.paint({-1, 8}, density), "no dependency on earlier painted materials");
    require(!plan(condition(R"({"type":"minecraft:steep","offset":1})", glass)), "no configurable slope threshold");
}

CIRCUIT_TEST("a surface hole uses the signed thickness even inside a second solid run") {
    const auto test = R"({"type":"minecraft:hole"})";
    const SpatialSurface::Definitions layers{{"minecraft:surface", R"({"firstOctave":-3,"amplitudes":[3.5,0,0.0625]})"}};
    const auto offset = R"({"type":"minecraft:y_above","anchor":{"absolute":0},
                            "surface_depth_multiplier":1,"add_stone_depth":false})";
    require(!plan(condition(test, glass)) && !plan(condition(R"({"type":"minecraft:hole","height":0})", glass), layers),
            "no missing thickness noise or extra fields");
    const auto holes = plan(condition(test, glass), layers).value();
    const auto above = plan(condition(offset, glass), layers).value();
    require(holes.uses_noise(), "a hole alone binds the primary field");
    std::vector<double> solid(384 * 256, 1.);
    std::fill_n(solid.begin() + 100 * 256, 256, -1.);
    int positive = 0, zero = 0, negative = 0;
    for (const auto pos : {contracts::ChunkPos{-1, -1}, contracts::ChunkPos{0, 0}}) {
        const auto expected = above.paint(pos, solid);
        const auto placed = holes.paint(pos, solid);
        for (int i = 0; i < 256; ++i) {
            const int value = expected[64 * 256 + i];
            if (value == 1) ++positive;
            else if (expected[63 * 256 + i] == 2) ++negative;
            else ++zero;
            require(placed[i] == value && placed[100 * 256 + i] == 0 && placed[383 * 256 + i] == value,
                    "sample the thickness once for the entire column");
        }
    }
    require(positive && zero && negative, "all signed thickness classes were exercised");
}

CIRCUIT_TEST("surface steepness uses a level water surface above the original bed") {
    const auto& bundle = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    const auto rule = auth::Json::parse(condition(R"({"type":"minecraft:steep"})", obsidian)).value();
    const auto flooded = SpatialSurface::compile(bundle, rule, "minecraft:stone", 41, {}, nullptr,
                                                 SpatialSurface::Sea{-44, false}).value();
    std::vector<double> density(384 * 256, -1.);
    for (int z = 0; z < 16; ++z)
        for (int x = 0; x < 16; ++x)
            for (int y = 0; y < (x == 2 ? 19 : x == 6 ? 24 : 12); ++y)
                density[y * 256 + z * 16 + x] = 1.;
    const auto painted = flooded.paint({0, -1}, density);
    require(painted[3] == 1 && painted[7] == 2 && painted[19 * 256 + 7] == 4 && painted[20 * 256 + 7] == 0,
            "submerged ledge hidden by water, four-block exposed cliff still visible");
}

CIRCUIT_TEST("a preliminary surface uses floored bilinear height and local depth across separated runs") {
    const auto test = R"({"type":"minecraft:above_preliminary_surface"})";
    const SpatialSurface::Definitions layer{{"minecraft:surface", R"({"firstOctave":-3,"amplitudes":[0]})"}};
    const auto rule = condition(test, glass);
    require(!plan(rule), "the surface thickness field is mandatory");
    const auto paint = plan(rule, layer).value();
    require(paint.needs_preliminary_surface(), "request corner samples once per chunk");
    std::vector<double> solid(384 * 256, 1.);
    std::fill_n(solid.begin() + 128 * 256, 256, -1.);
    for (auto corners : {std::optional<server::PreliminarySurface>{}, std::optional{server::PreliminarySurface{0, 1, -65, 3}}}) {
        bool refused = false;
        try { (void)paint.paint({}, solid, corners); } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "missing or unbounded elevations cannot paint a column");
    }
    const auto placed = paint.paint({-2, -3}, solid, server::PreliminarySurface{-8,4,16,36});
    const auto at = [&](int x, int y, int z) { return placed[(y + 64) * 256 + z * 16 + x]; };
    // At X=1,Z=0 the fraction is -7.25. A depth of three moves the
    // floor down another five blocks. The southeast corner contributes
    // an extra two blocks to the interpolated height at X=8,Z=8.
    require(at(1, -14, 0) == 1 && at(1, -13, 0) == 2 && at(8, 6, 8) == 1 && at(8, 7, 8) == 2,
            "negative flooring, all four corners and an inclusive threshold");
    require(at(1, 64, 0) == 0 && at(1, 65, 0) == 2, "a gap does not change the estimate");
}

CIRCUIT_TEST("a missing preliminary surface only masks columns with a nonzero corner weight") {
    const SpatialSurface::Definitions layer{{"minecraft:surface", R"({"firstOctave":-3,"amplitudes":[0]})"}};
    const auto rule = condition(R"({"type":"minecraft:above_preliminary_surface"})", glass);
    const auto paint = plan(rule, layer).value();
    const std::vector<double> solid(384 * 256, 1.);
    for (int missing = 0; missing < 4; ++missing) {
        server::PreliminarySurface corners{-64, -64, -64, -64};
        corners[missing].reset();
        const auto placed = paint.paint({-2, -3}, solid, corners);
        for (int z = 0; z < 16; ++z) for (int x = 0; x < 16; ++x) {
            const bool masked = (missing % 2 == 0 || x > 0) && (missing < 2 || z > 0);
            const auto column = z * 16 + x;
            require(placed[column] == (masked ? 1 : 2) && placed[383 * 256 + column] == (masked ? 1 : 2),
                    "a zero weight drops that corner, an actual bottom crossing paints the entire run");
        }
    }
    const auto empty = paint.paint({}, solid, server::PreliminarySurface{});
    require(std::ranges::all_of(empty, [](auto layer) { return layer == 1; }), "no scan ever crossed the threshold");
}

CIRCUIT_TEST("a spire of a changed noise ends at the top of the world") {
    // The amplitudes of a pack raise the plateaus of the eroded badlands above any build height.
    const SpatialSurface::Definitions noises{
        {"minecraft:surface", R"({"firstOctave":-6,"amplitudes":[1,1,1]})"},
        {"minecraft:clay_bands_offset", R"({"firstOctave":-8,"amplitudes":[1]})"},
        {"minecraft:badlands_surface", R"({"firstOctave":-6,"amplitudes":[4,4,4]})"},
        {"minecraft:badlands_pillar", R"({"firstOctave":-2,"amplitudes":[1,1,1,1]})"},
        {"minecraft:badlands_pillar_roof", R"({"firstOctave":-8,"amplitudes":[16]})"}};
    using gameplay::BiomeField;
    using server::AquiferCell;
    const auto& b = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    const std::array names{std::string("minecraft:eroded_badlands"), std::string("minecraft:plains")};
    const auto source = BiomeField::create(b, 17, names, [](contracts::ChunkPos) { return BiomeField::Cells(1536); }).value();
    const server::BiomeMap map{source, [](contracts::ChunkPos) { return BiomeField::Cells(3456); }};
    const auto rules = SpatialSurface::compile(b, auth::Json::parse(obsidian).value(), "minecraft:stone", 17, noises, &map,
                                               SpatialSurface::Sea{63, false, true}, std::vector<float>{2.f, 2.f}).value();
    std::vector<double> density(98304, -1.);
    std::vector<AquiferCell> cells(density.size(), AquiferCell::air);
    std::fill_n(density.begin(), 128 * 256, 1.);
    std::fill_n(cells.begin(), 128 * 256, AquiferCell::solid);
    int whole{};
    for (int x = -400; x < 400; x += 40) for (int z = -400; z < 400; z += 40) {
        const auto out = rules.paint({x, z}, density, server::PreliminarySurface{60, 60, 60, 60}, cells);
        for (int i = 0; i < 256; ++i) {
            bool open = false;
            for (int level = 0; level < 384; ++level) {
                const bool solid = out[static_cast<std::size_t>(level * 256 + i)];
                require(level < 128 ? solid : !(open && solid), "one run from the ground to the top of the spire");
                open |= !solid;
            }
            whole += !open;
        }
    }
    require(whole > 0, "some spires fill the column");
}

// Only the undefined behaviour sanitizer sees this one fail: the distance from
// the bottom of the world to a surface that does not exist.
CIRCUIT_TEST("a rule without a preliminary surface paints a column with pools") {
    const auto rules = SpatialSurface::compile(**contracts::BundleRegistry::select_for_simulation("java-1.21.8"),
        auth::Json::parse(condition(R"({"type":"minecraft:vertical_gradient","random_name":"lab:r",
            "true_at_and_below":{"absolute":-60},"false_at_and_above":{"absolute":-55}})", obsidian)).value(),
        "minecraft:stone", 17, {}, nullptr, SpatialSurface::Sea{63, false, true}).value();
    const std::vector<double> density(98304, 1.);
    const std::vector<server::AquiferCell> cells(density.size(), server::AquiferCell::solid);
    const auto out = rules.paint({}, density, {}, cells);
    const auto names = rules.materials();
    const auto slot = [&](int level, int i) { return names[out[static_cast<std::size_t>(level * 256 + i)] - 1u]; };
    for (int i = 0; i < 256; ++i)
        require(slot(3, i) == "minecraft:obsidian" && slot(12, i) == "minecraft:stone" && slot(383, i) == "minecraft:stone", "both sides of the gradient");
}
} // namespace
