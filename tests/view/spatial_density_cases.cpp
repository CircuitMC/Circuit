// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/aquifer.hpp"
#include "../../src/server/density_json.hpp"
#include "../../src/server/spatial_density.hpp"
#include <circuit/data/packs.hpp>
#include "../../src/server/terrain_noise.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace {
using namespace circuit;
using test::require;
using server::SpatialDensity;
using Resources = SpatialDensity::Definitions;

const std::string height =
    R"({"type":"y_clamped_gradient","from_y":-64,"to_y":319,"from_value":1.5,"to_value":-1.5})";
const std::string ridge = R"({"type":"noise","noise":"lab:ridge","xz_scale":1,"y_scale":0})";
const std::string under = R"({"type":"noise","noise":"lab:plates","xz_scale":1.75,"y_scale":1.125})";
const std::string edge = R"({"type":"noise","noise":"lab:border","xz_scale":0.625,"y_scale":0.75})";
const Resources resources{
    {"lab:ridge", R"({"firstOctave":-3,"amplitudes":[1]})"},
    {"lab:plates", R"({"firstOctave":-6,"amplitudes":[1,0,0.5,0.125]})"},
    {"lab:border", R"({"firstOctave":-4,"amplitudes":[0,1,0.25,0,0]})"}};

std::string unary(std::string_view name, const std::string& arg) {
    return R"({"type":"minecraft:)" + std::string(name) + R"(","argument":)" + arg + "}";
}
std::string binary(std::string_view name, const std::string& a, const std::string& b) {
    return R"({"type":")" + std::string(name) + R"(","argument1":)" + a + R"(,"argument2":)" + b + "}";
}

auto profile(std::string_view expression, const Resources& graph = {}, std::int64_t seed = 835017,
             int width = 4, int cell = 4, contracts::WorldShape shape = {-64, 384}) {
    return SpatialDensity::compile(auth::Json::parse(expression).value(), graph, resources, seed, shape, width, cell);
}

double cell(const std::vector<double>& column, int x, int y, int z) {
    return column.at(((y + 64) * 16 + z) * 16 + x);
}

CIRCUIT_TEST("spatial density rounds the gradient product before the zero threshold") {
    const auto field = profile(R"({"type":"y_clamped_gradient","from_y":0,"to_y":3,"from_value":1,"to_value":-2})").value();
    SpatialDensity::Work work;
    require(field.point(0, 1, 0, work) == 0. && cell(field.column({}), 0, 1, 0) == 0.,
            "separate rounding keeps the surface below Y=1");
}

CIRCUIT_TEST("spatial density reproduces the three named terrain profiles across distant and adjacent columns") {
    // Stone counts for the ten observed chunks from each custom preset.
    // Each pair of release servers generated the chunks in opposite order.
    const auto check = [](std::int64_t seed, const std::string& signal, bool interpolate, int step, int expected) {
        auto shape = binary("add", signal, R"("lab:y")");
        if (interpolate) shape = unary("interpolated", shape);
        const auto field = profile(R"("lab:shape")", {{"lab:shape", unary("squeeze", shape)}, {"lab:y", height}},
                                   seed, 4, step).value();
        int total{};
        for (contracts::ChunkPos p : std::array<contracts::ChunkPos, 10>{{
                 {-1, -1}, {-1, 0}, {0, -1}, {0, 0}, {1, 0}, {255, 0}, {256, 0}, {256, -1}, {-515, 457}, {-514, 457}}}) {
            const auto samples = field.column(p);
            require(samples.size() == 384 * 256, "one sample per block");
            total += static_cast<int>(std::ranges::count_if(samples, [](double value) { return value > 0.; }));
        }
        require(total == expected, "stone before the surface pass");
    };
    check(835017, ridge, false, 4, 488474);
    check(-7294161942382654731LL, under, false, 8, 502182);
    check(-1840961412, edge, true, 4, 495178);
}

CIRCUIT_TEST("spatial interpolation reads the far corner in all three axes and shares a node with direct sampling") {
    const auto grid = unary("interpolated", R"("lab:field")");
    const auto mixed = binary("add", R"("lab:field")", unary("interpolated", grid));
    const Resources graph{{"lab:field", under}};
    const auto field = profile(mixed, graph, 835017, 8, 16).value();
    const auto direct = profile(under).value();
    const auto left = field.column({-1, -1});
    const auto right = field.column({0, -1});
    require(field.column({-1, -1}) == left, "reverse order leaves the same exact samples");
    const auto a = direct.column({-1, -1});
    const auto b = direct.column({0, -1});
    require(cell(right, 0, 16, 8) == 2 * cell(b, 0, 16, 8), "grid point on the shared edge");
    const auto noise = server::TerrainNoise::compile(835017, "lab:plates", auth::Json::parse(resources.at("lab:plates")).value()).value();
    double expected = cell(a, 15, 319, 15);
    for (int y : {304, 320}) for (int z : {-8, 0}) for (int x : {-8, 0}) {
        const double weight = (x ? 1. : 7.) * (z ? 1. : 7.) * (y == 304 ? 1. : 15.) / (8 * 8 * 16);
        expected += weight * noise.sample(x * 1.75, y * 1.125, z * 1.75);
    }
    require(std::abs(cell(left, 15, 319, 15) - expected) < 1e-13, "full trilinear far edge");
}

CIRCUIT_TEST("shift functions and vertical shifts are sampled at their actual absolute coordinates") {
    const auto def = R"({"type":"shifted_noise","noise":"lab:ridge","xz_scale":0.5,"y_scale":0,
        "shift_x":{"type":"shift_a","argument":"lab:border"},"shift_y":{"type":"shift","argument":"lab:border"},
        "shift_z":{"type":"shift_b","argument":"lab:border"}})";
    const auto samples = profile(def).value().column({-3, 1});
    const auto make = [](const char* key) {
        return server::TerrainNoise::compile(835017, key, auth::Json::parse(resources.at(key)).value()).value();
    };
    const auto offset = make("lab:border"), value = make("lab:ridge");
    for (int y : {-64, -61, -1, 71, 309}) {
        const double x = -46., z = 23.;
        const auto a = 4. * offset.sample(x / 4., 0., z / 4.);
        const auto b = 4. * offset.sample(x / 4., y / 4., z / 4.);
        const auto c = 4. * offset.sample(z / 4., x / 4., 0.);
        require(cell(samples, 2, y, 7) == value.sample(x / 2. + a, b, z / 2. + c), "shifted Y remains live");
    }
}

CIRCUIT_TEST("two dimensional caches preserve named horizontal samples and vertical choices remain half open") {
    const auto choice = R"({"type":"range_choice","input":{"type":"y_clamped_gradient",
        "from_y":-1,"to_y":2,"from_value":-1,"to_value":2},"min_inclusive":0,"max_exclusive":2,
        "when_in_range":"lab:hit","when_out_of_range":{"type":"constant","argument":-2}})";
    const auto cached = unary("cache_once", unary("cache_2d", ridge));
    const auto cap = R"({"type":"clamp","input":"lab:v","min":0,"max":1})";
    const auto folded = unary("abs", unary("quarter_negative", unary("half_negative", unary("cube", "-2"))));
    const auto op = binary("max", "0", binary("min", "1", binary("mul", folded, unary("square", cached))));
    const auto samples = profile(choice, {{"lab:v", op}, {"lab:hit", cap}}).value().column({0, 0});
    const auto raw = profile(ridge).value().column({0, 0});
    const double v = cell(raw, 11, -64, 13);
    for (int y : {-64, -1, 0, 1, 2, 319})
        require(cell(samples, 11, y, 13) == (y == 0 || y == 1 ? std::min(1., v * v) : -2.), "range and field at height");
}

CIRCUIT_TEST("a spatial graph cannot hide invalid resources behind a dead branch or multiply reference work") {
    for (auto arg : {"false", "null", R"({"type":"noise","xz_scale":1,"y_scale":0,"noise":"lab:none"})",
                     R"({"type":"noise","xz_scale":1000001,"y_scale":0,"noise":"lab:ridge"})",
                     R"({"type":"noise","xz_scale":0,"y_scale":-1000001,"noise":"lab:ridge"})",
                     R"({"type":"min","argument1":1,"argument2":1,"extra":0})",
                     R"({"type":"range_choice","input":1,"min_inclusive":0,"max_exclusive":2,
                          "when_in_range":1,"when_out_of_range":"lab:missing"})", R"("bad/../key")"})
        require(!profile(arg), "invalid node");
    require(!profile(unary("cache_2d", under)) && !profile(unary("cube", "1000000")), "shape and magnitude bounds");
    require(!profile(R"("x")", {{"minecraft:x",R"("y")"},{"minecraft:y",R"("x")"}}), "cyclic references");
    require(!profile(R"("x")", {{"minecraft:x",std::string(2 * 1024 * 1024 + 1, ' ')}}), "resource byte limit");
    Resources graph;
    for (int i = 0; i < 80; ++i) {
        const auto link = "\"lab:r" + std::to_string(i + 1) + "\"";
        graph["lab:r" + std::to_string(i)] = i < 79 ? binary("add", link, link) : "1";
    }
    require(!profile(R"("lab:r0")", graph), "bounded reference chain");
    graph["lab:r12"] = "1";
    require(profile(R"("lab:r0")", graph).value().column({0, 0}).front() == 4096., "one shared node per reference");
    for (int step : {-1, 0, 1, 3, 5, 12, 20, INT32_MAX})
        require(!profile(ridge, {}, 0, step) && !profile(ridge, {}, 0, 4, step), "invalid cell shape");
    require(!profile("1", {}, 0, 4, 4, {0, INT32_MAX}), "height bound");
    bool failed{};
    try { (void)profile("1").value().column({0, INT32_MIN}); }
    catch (const std::out_of_range&) { failed = true; }
    require(failed, "overflow before computing absolute coordinates");
}

CIRCUIT_TEST("spatial splines interpolate independent tangents, exact knots and linear tails") {
    const Resources functions{{"lab:y", R"({"type":"y_clamped_gradient","from_y":-64,"to_y":256,
                                              "from_value":-64,"to_value":256})"}};
    const auto model = profile(R"({"type":"minecraft:spline","spline":{"coordinate":"lab:y","points":[
        {"location":-32,"value":2,"derivative":-0.5},
        {"location":32,"value":10,"derivative":0.25},
        {"location":48,"value":3,"derivative":0}]}})", functions).value();
    const auto column = model.column({-294, 106});
    const auto hermite = [](double t, double a, double b, double d, double e) {
        const double u = 1. - t;
        return a * (1. + 2. * t) * u * u + b * (1. + 2. * u) * t * t + t * u * (u * d - t * e);
    };
    for (int y = -64; y < 320; ++y) {
        const double expected = y < -32 ? 2. - (y + 32) / 2. :
            y < 32 ? hermite((y + 32) / 64., 2, 10, -32, 16) :
            y < 48 ? hermite((y - 32) / 16., 10, 3, 4, 0) : 3.;
        require(cell(column, 11, y, 13) == expected, "two equivalent forms at dyadic coordinates");
    }
    const auto scalar = profile(R"({"type":"spline","spline":0.1})").value();
    require(scalar.column({}).front() == static_cast<double>(0.1f), "single precision constant");
}

CIRCUIT_TEST("spatial splines track vertical ordinates inside interpolated grids and named references") {
    const Resources graph{
        {"lab:y", R"({"type":"y_clamped_gradient","from_y":-64,"to_y":256,"from_value":-64,"to_value":256})"},
        {"lab:x", R"({"type":"spline","spline":{"coordinate":0.5,"points":[
             {"location":0,"value":0,"derivative":0},
             {"location":1,"derivative":0,"value":{"coordinate":"lab:y","points":[
                 {"location":0,"value":3,"derivative":2}]}}]}})"}};
    const auto direct = R"("lab:x")";
    const auto combined = profile(binary("add", direct, unary("interpolated", direct)), graph).value();
    const auto values = combined.column({1, -1});
    for (int y = -64; y < 256; ++y)
        require(cell(values, 15, y, 15) == 3. + 2. * y, "both schedules reach the nested knot");
    require(!profile(unary("cache_2d", direct), graph), "an ordinate can depend on height");
}

CIRCUIT_TEST("spatial splines reject bad shapes, circular coordinates and collapsed float locations") {
    const auto curve = [](const std::string& points) {
        return R"({"type":"spline","spline":{"coordinate":0,"points":[)" + points + "]}}";
    };
    const std::string first = R"({"location":1,"derivative":0,"value":1})";
    for (const auto& invalid : std::array<std::string, 9>{
             "", "{}", first + "," + first, first + R"(,{"location":1.00000001,"derivative":0,"value":2})",
             first + R"(,{"location":0,"derivative":0,"value":0})",
             R"({"location":0,"derivative":0,"value":"lab:y"})", R"({"location":0,"value":3})",
             R"({"location":0,"derivative":true,"value":0})", R"({"location":100000,"derivative":100000,"value":0})"})
        require(!profile(curve(invalid)), "reject unsupported or unsafe control points");
    require(!profile(R"("lab:recursive")", {{"lab:recursive",
        R"({"type":"spline","spline":{"coordinate":"lab:recursive","points":[)" + first + "]}}"}}),
        "the coordinate graph must be acyclic");
}

CIRCUIT_TEST("flat density caches sample the minimum corner of each global quart at height zero") {
    const auto def = binary("add", under, height);
    const auto raw = profile(def).value();
    const auto flat = unary("flat_cache", R"("lab:raw")");
    const Resources names{{"lab:raw", def}, {"lab:flat", flat}};
    const auto top = profile(unary("cache_2d", unary("flat_cache", R"("lab:flat")")), names).value();
    const auto shared = profile(binary("add", R"("lab:raw")", R"("lab:flat")"), names).value();
    const auto wrapped = profile(unary("cache_all_in_cell", R"("lab:raw")"), names).value();
    for (contracts::ChunkPos pos : std::array<contracts::ChunkPos, 3>{{{-257, 0}, {-1, -1}, {256, 2}}}) {
        const auto original = raw.column(pos), cached = top.column(pos), both = shared.column(pos);
        const auto compact = top.quart_column(pos);
        require(wrapped.column(pos) == original, "cell caches never flatten a vertical signal");
        for (int z = 0; z < 16; ++z) for (int x = 0; x < 16; ++x) {
            const auto value = cell(original, x - x % 4, 0, z - z % 4);
            for (int y = -64; y < 320; ++y) {
                require(cell(cached, x, y, z) == value, "use Y=0 even when the first output is below zero");
                require(cell(both, x, y, z) == cell(original, x, y, z) + value, "keep the uncached path independent");
                if (x % 4 == 0 && z % 4 == 0 && y % 4 == 0)
                    require(compact[((y + 64) / 4 * 4 + z / 4) * 4 + x / 4] == value, "same biome samples");
            }
        }
    }
}

CIRCUIT_TEST("flat density caches cross interpolation corners and all sides of a biome window") {
    const Resources names{{"lab:raw", under}, {"lab:tile", unary("flat_cache", R"("lab:raw")")}};
    const auto base = profile(under).value();
    const auto combined = binary("add", R"("lab:tile")", unary("interpolated", R"("lab:tile")"));
    for (int width : {4, 8, 16}) {
        const auto field = profile(combined, names, 835017, width, 8).value();
        const auto area = field.quart_window({-1, -1});
        for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) {
            const contracts::ChunkPos pos{-1 + dx, -1 + dz};
            const auto column = field.column(pos);
            const auto input = base.column(pos);
            for (int y : {-64, -8, 0, 4, 316}) {
                require(cell(column, 0, y, 0) == 2 * cell(input, 0, 0, 0), "the tile is shared with the grid");
                for (int z = 0; z < 4; ++z) for (int x = 0; x < 4; ++x) {
                    const int u = 1 + dx * 4 + x, v = 1 + dz * 4 + z;
                    if (u < 0 || u > 5 || v < 0 || v > 5) continue;
                    require(area[((y + 64) / 4 * 6 + v) * 6 + u] == cell(column, 4 * x, y, 4 * z),
                            "all interpolation edges use the same cached input");
                }
            }
        }
    }
    require(!profile(unary("flat_cache", R"("lab:unknown")")) &&
            !profile(R"({"type":"flat_cache","argument":0,"size":2})") &&
            !profile(R"({"type":"cache_all_in_cell","argument":0,"argument":1})"),
            "caching does not hide invalid resources or options");
}

std::string rarity_rule(std::string_view mapper, const std::string& selector) {
    return R"({"type":"minecraft:weird_scaled_sampler","noise":"lab:plates","rarity_value_mapper":")" +
           std::string(mapper) + R"(","input":)" + selector + "}";
}

CIRCUIT_TEST("spatial rarity selects the next scale at each inclusive boundary") {
    const auto source = server::TerrainNoise::compile(835017, "lab:plates",
                                                       auth::Json::parse(resources.at("lab:plates")).value()).value();
    const auto check = [&](const char* mode, const std::string& input, double scale) {
        const auto graph = profile(rarity_rule(mode, input)).value();
        require(graph.uses_noise(), "not a height field");
        const auto column = graph.column({-2, 3});
        for (int y : {-62, 8, 173, 319}) {
            const auto sample = source.sample(-19 / scale, y / scale, 51 / scale);
            require(cell(column, 13, y, 3) == std::abs(sample) * scale, "absolute coordinates before scaling");
        }
    };
    check("type_1", "-0.50000001", .75);
    check("type_1", "-0.5", 1.);
    check("type_1", "0", 1.5);
    check("type_1", "0.5", 2.);
    check("type_2", "-0.75000001", .5);
    check("type_2", "-0.75", .75);
    check("type_2", "-0.5", 1.);
    check("type_2", "0.5", 2.);
    check("type_2", "0.75", 3.);
    require(!profile(rarity_rule("type_3", height)) && !profile(rarity_rule("type_1", R"("lab:absent")")),
            "validate the mapper and its input graph before generating a chunk");
}

CIRCUIT_TEST("preliminary surface scans grid corners at the configured vertical resolution") {
    const auto ramp = R"({"type":"y_clamped_gradient","from_y":0,"to_y":64,"from_value":1,"to_value":0})";
    const auto four = profile(ramp).value().preliminary_surface({-2,3});
    const auto eight = profile(unary("interpolated", ramp), {}, 1, 8, 8).value().preliminary_surface({-2,3});
    require(four == server::PreliminarySurface{36,36,36,36} && eight == server::PreliminarySurface{32,32,32,32}, "step down by whole cells");
    const auto equal = profile("0.390625").value().preliminary_surface({0,0});
    const auto higher = profile("0.390626").value().preliminary_surface({0,0});
    require(equal == server::PreliminarySurface{} && higher == server::PreliminarySurface{320,320,320,320}, "strict cutoff and top sample");
    const auto limit = R"({"type":"y_clamped_gradient","from_y":-64,"to_y":-60,"from_value":1,"to_value":0})";
    require(profile(limit).value().preliminary_surface({0,0}) == server::PreliminarySurface{-64,-64,-64,-64},
            "a crossing at the lowest sample is distinct from no crossing");
    require(profile(unary("flat_cache", ramp)).value().preliminary_surface({1,2}) == higher,
            "a flat cache is evaluated at zero, not at the first height visited");
}

CIRCUIT_TEST("adjacent preliminary surface estimates share noise vertices in either traversal order") {
    const auto graph = profile(binary("add", ridge, R"("lab:y")"), {{"lab:y", height}}, 1121, 4, 4).value();
    const auto west = graph.preliminary_surface({-1, -1});
    const auto east = graph.preliminary_surface({0, -1});
    const auto south = graph.preliminary_surface({-1, 0});
    require(west[1] == east[0] && west[3] == east[2] && west[2] == south[0] && west[3] == south[1], "shared edges");
    require(west == graph.preliminary_surface({-1, -1}) && west[0] != west[3], "global samples, no loaded neighbours");
}

CIRCUIT_TEST("new spatial profiles preserve interpolation and noise through named blending inputs") {
    const Resources defs{
        {"lab:field", unary("interpolated", binary("add", ridge, height))},
        {"lab:mix", R"({"type":"minecraft:blend_density","argument":"lab:field"})"}};
    const auto offset = binary("add", R"({"type":"blend_offset"})", R"({"type":"beardifier"})");
    const auto new_chunk = binary("mul", R"({"type":"minecraft:blend_alpha"})", R"("lab:mix")");
    const auto actual = profile(binary("add", offset, new_chunk), defs).value();
    const auto expected = profile(R"("lab:field")", defs).value();
    require(actual.uses_noise() && actual.column({-1, 0}) == expected.column({-1, 0}) &&
            actual.column({0, 0}) == expected.column({0, 0}), "no old neighbours or structure influence at either edge");
    require(!profile(R"({"type":"blend_density","input":1})") &&
            !profile(R"({"type":"blend_density","argument":"lab:missing"})") &&
            !profile(R"({"type":"blend_offset","argument":2})") && !profile(R"({"type":"beardifier","input":2})"),
            "malformed blending nodes never become constants");
}

CIRCUIT_TEST("old blended noise follows all three fields over seams and negative positions") {
    // Stone counts in order, from ten air/stone columns in each of three
    // original data packs. Both target releases agreed on every cell.
    constexpr std::array<contracts::ChunkPos, 10> positions{{
        {-1, -1}, {-1, 0}, {0, -1}, {0, 0}, {1, 0}, {255, 0}, {256, 0}, {256, -1}, {-515, 457}, {-514, 457}}};
    const auto check = [&](std::int64_t seed, int step, const std::string& input, const std::array<int, 10>& expected) {
        auto shape = unary("squeeze", unary("interpolated", binary("add", input, R"("lab:y")")));
        const auto field = profile(shape, {{"lab:y", height}}, seed, 4, step).value();
        require(field.uses_noise(), "requires the spatial reader without a named noise bank");
        const auto first = field.column(positions.back());
        for (std::size_t i = 0; i < positions.size(); ++i) {
            const auto samples = field.column(positions[i]);
            require(std::ranges::count_if(samples, [](double d) { return d > 0.; }) == expected[i],
                    "stone count before the surface pass");
        }
        require(first == field.column(positions.back()), "sampling does not consume randomness");
    };
    check(835017, 8, R"({"type":"old_blended_noise","xz_scale":0.25,"y_scale":0.125,)"
                     R"("xz_factor":80,"y_factor":160,"smear_scale_multiplier":8})",
          {56351, 55470, 54489, 53111, 52031, 53632, 57881, 53549, 49544, 51227});
    check(-7294161942382654731LL, 4, R"({"type":"minecraft:old_blended_noise","xz_scale":1,"y_scale":0.78,)"
                                      R"("xz_factor":8.55,"y_factor":4.275,"smear_scale_multiplier":1})",
          {50646, 46190, 48512, 44736, 42242, 46697, 48745, 47418, 41457, 41531});
    check(-1840961412, 16, R"({"type":"old_blended_noise","xz_scale":0.016,"y_scale":0.018,)"
                           R"("xz_factor":1.7,"y_factor":13.25,"smear_scale_multiplier":2.5})",
          {46456, 42945, 44535, 43094, 44748, 47210, 47077, 46915, 57417, 56325});
}

CIRCUIT_TEST("old blended noise validates scales and cannot be treated as constant in height") {
    const std::string bounds = R"({"type":"old_blended_noise","xz_scale":0.001,"y_scale":1000,)"
                               R"("xz_factor":1000,"y_factor":0.001,"smear_scale_multiplier":8})";
    require(profile(bounds).has_value() && !profile(unary("cache_2d", bounds)), "scale limits and Y dependence");
    require(!profile(bounds, {}, 0, 4, 12), "the lower edge must align with the vertical grid");
    const auto bad = [&](std::string_view key, std::string_view replacement) {
        std::string s = bounds;
        s.replace(s.find(key), key.size(), replacement);
        require(!profile(s), "malformed blend rejected before allocation");
    };
    bad("0.001", "0.00099");
    bad("1000", "1001");
    bad("factor\":1000", "factor\":0");
    bad("factor\":0.001", "factor\":false");
    bad("multiplier\":8", "multiplier\":0.99");
    bad("multiplier\":8", "multiplier\":8.1");
    bad("multiplier\":8", "multiplier\":1,\"extra\":0");
}


CIRCUIT_TEST("spatial noise accepts high frequencies without aliasing distinct spline ordinates") {
    const auto field = profile(R"({"type":"noise","xz_scale":1000000,"y_scale":-2048.5,"noise":"lab:plates"})").value();
    const auto noise = server::TerrainNoise::compile(835017, "lab:plates", auth::Json::parse(resources.at("lab:plates")).value()).value();
    SpatialDensity::Work work;
    for (const int x : {-29999983, -17, 0, 37, 29999983}) {
        for (const int y : {-64, 0, 319}) {
            const double expected = noise.sample(x * 1.e6, y * -2048.5, x * -1.e6);
            require(field.point(x, y, -x, work) == expected, "wrap each octave at the scaled coordinate");
        }
    }

    // Count every parsed ordinate against the input budget, but allow
    // repeated literals to share a register after the float conversion.
    auto spline = [](bool distinct) {
        std::string text = R"({"type":"spline","spline":{"coordinate":)" + height + R"(,"points":[)";
        for (int i = 0; i < 600; ++i) {
            if (i) text += ',';
            text += R"({"location":)" + std::to_string(i - 300) + R"(,"derivative":0,"value":)" +
                    std::to_string(distinct ? i : i % 3) + "}";
        }
        return text + "]}}";
    };
    const auto compact = profile(spline(false)).value();
    require(compact.point(0, -64, 0, work) == 1.5 && compact.point(0, 319, 0, work) == 1.5,
            "piecewise cubic interpolation across repeated values");
    require(!profile(spline(true)), "bounded register budget still rejects distinct literals");
    const auto signed_zeros = profile(R"({"type":"range_choice","input":1,"min_inclusive":0,"max_exclusive":1,
                                         "when_in_range":0.0,"when_out_of_range":-0.0})").value();
    require(std::signbit(signed_zeros.point(0, 0, 0, work)), "literal sign survives interning");
}

CIRCUIT_TEST("all named noise settings in each supplied server pack have executable spatial density channels") {
    for (const int version : {769, 772}) {
        const auto* jar = test::official_jar(version == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(version == 769 ? "java-1.21.4" : "java-1.21.8");
        const auto pack = data::DataPacks::load(bundle, {jar, {}}, {}).value();
        const auto* functions = pack.resources("worldgen/density_function");
        const auto* noises = pack.resources("worldgen/noise");
        const auto* settings = pack.resources("worldgen/noise_settings");
        require(functions && noises && settings && settings->size() == 7, "complete built-in noise registries");
        using namespace server::density_json;
        for (const auto& [id, bytes] : *settings) {
            const auto entry = Json::parse(bytes).value();
            const auto& noise = object(entry, "noise", 4);
            const contracts::WorldShape shape{integer(noise, "min_y", -2048, 2048), integer(noise, "height", 16, 384)};
            const auto width = 4 * integer(noise, "size_horizontal", 1, 4);
            const auto step = 4 * integer(noise, "size_vertical", 1, 4);
            const auto mode = field(entry, "legacy_random_source").as_bool() ? server::NoiseRandom::legacy
                                                                            : server::NoiseRandom::modern;
            for (const auto& [channel, expr] : object(entry, "noise_router", 15).members()) {
                auto graph = SpatialDensity::compile(expr, *functions, *noises, 41, shape, width, step, mode);
                require(graph.has_value(), id + "/" + channel);
                SpatialDensity::Work work;
                const double initial = graph->point(-193, shape.min_y, 144, work);
                const double other = graph->point(77, shape.min_y + shape.height - 1, -93, work);
                require(std::isfinite(initial) && std::isfinite(other) && graph->point(-193, shape.min_y, 144, work) == initial,
                        "repeatable samples through every channel");
            }
        }
    }
}

CIRCUIT_TEST("the ground of a column has the sign of every density and the density itself where it is asked") {
    // Caves below a surface, an entrance that only some cells can need, and a
    // cell-wise interpolation around both.
    const auto sloped = binary("add", R"("lab:y")", ridge);
    const auto choice = R"({"type":"range_choice","input":"lab:slope","min_inclusive":-1000000,"max_exclusive":0.4,
        "when_in_range":)" + binary("min", R"("lab:slope")", binary("mul", "5", edge)) +
        R"(,"when_out_of_range":)" + binary("max", binary("min", under, edge), binary("add", "-0.6", unary("square", under))) + "}";
    const Resources graph{{"lab:y", height}, {"lab:slope", unary("cache_once", sloped)}, {"lab:caves", choice}};
    for (const auto& root : {unary("squeeze", unary("interpolated", R"("lab:caves")")),
                             binary("min", unary("interpolated", R"("lab:caves")"), binary("add", "0.3", edge)),
                             binary("mul", "0.64", unary("interpolated", unary("blend_density", R"("lab:caves")"))), choice}) {
        const auto field = profile(root, graph, 835017, 4, 8).value();
        for (const contracts::ChunkPos pos : {contracts::ChunkPos{-1, 0}, {256, -1}}) {
            const auto whole = field.column(pos);
            server::TileLevels exact{};
            for (int tile = 0; tile < 16; ++tile) exact[static_cast<std::size_t>(tile)] = server::LevelMask::range(tile * 20, tile * 24 + 7);
            const auto ground = field.ground(pos, exact);
            require(ground.solid.size() == whole.size() && std::ranges::count_if(whole, [](double v) { return v > 0.; }) > 1000,
                    "the sample has ground");
            for (int i = 0; i < static_cast<int>(whole.size()); ++i) {
                const auto at = static_cast<std::size_t>(i);
                const auto tile = static_cast<std::size_t>(i / 64 % 4 * 4 + i / 4 % 4);
                require(ground.solid[at] == (whole[at] > 0.), "solid or open");
                require(whole[at] > 0. || !exact[tile].test(i / 256) || ground.density[at] == whole[at], "an open cell that was asked");
            }
        }
    }
}

CIRCUIT_TEST("a column interpolates between the corners of its noise cells for every width of a cell") {
    // Outside a column the interpolated function itself is known at any point.
    for (const int width : {4, 8, 16}) for (const int rise : {4, 8}) {
        const auto field = profile(unary("interpolated", binary("add", R"("lab:y")", under)), {{"lab:y", height}}, 835017, width, rise).value();
        SpatialDensity::Work work;
        for (const contracts::ChunkPos pos : {contracts::ChunkPos{0, 0}, {-1, 2}, {5, -7}}) {
            const auto between = [](double a, double b, double t) { return a + t * (b - a); };
            const auto below = [](int v, int size) { return v - ((v % size) + size) % size; };
            const auto whole = field.column(pos);
            const auto ground = field.ground(pos, {});
            server::BlockLevels wanted{};
            wanted.fill(server::LevelMask::range(100, 140));
            const auto part = field.sparse(pos, wanted, 0., -1.);
            const auto quarts = field.quart_column(pos);
            for (int i = 0; i < static_cast<int>(whole.size()); ++i) {
                const auto at = static_cast<std::size_t>(i);
                require(ground.solid[at] == (whole[at] > 0.), "the ground has the same sign");
                const int level = i / 256, x = pos.x * 16 + i % 16, z = pos.z * 16 + i / 16 % 16;
                if (level >= 100 && level < 140) require(part[at] == whole[at], "a wanted level");
                if (level % 4 == 0 && x % 4 == 0 && z % 4 == 0)
                    require(quarts[static_cast<std::size_t>((level / 4 * 4 + i / 64 % 4) * 4 + i % 16 / 4)] == whole[at], "a quart");
                if (i % 97) continue;
                const int y = level - 64, left = below(x, width), low = below(y, rise), back = below(z, width);
                const auto edge = [&](int px, int pz) {
                    return between(field.point(px, low, pz, work), field.point(px, low + rise, pz, work), (y - low) / static_cast<double>(rise));
                };
                const auto side = [&](int pz) { return between(edge(left, pz), edge(left + width, pz), (x - left) / static_cast<double>(width)); };
                require(whole[at] == between(side(back), side(back + width), (z - back) / static_cast<double>(width)),
                        "interpolated between the corners of its cell");
            }
        }
    }
}

CIRCUIT_TEST("a sparse column holds the density at each wanted level outside the idle range") {
    const auto cave = unary("interpolated", binary("add", R"("lab:y")", under));
    for (const auto& root : {cave, binary("max", unary("abs", cave), binary("mul", "0.5", edge)), under}) {
        const auto field = profile(root, {{"lab:y", height}}, 835017, 4, 8).value();
        const auto whole = field.column({-1, 3});
        server::BlockLevels wanted{};
        for (int i = 0; i < 256; ++i) if (i % 7 != 3) wanted[static_cast<std::size_t>(i)] = server::LevelMask::range(i, i + 90);
        const auto all = field.sparse({-1, 3}, wanted, 0., -1.);
        const auto part = field.sparse({-1, 3}, wanted, -.25, .5);
        int skipped{};
        for (int i = 0; i < static_cast<int>(whole.size()); ++i) {
            const auto at = static_cast<std::size_t>(i);
            const bool asked = wanted[at % 256].test(i / 256);
            if (!asked) continue;
            require(all[at] == whole[at], "the whole demand");
            require(part[at] == all[at] || (part[at] == 0. && whole[at] >= -.25 && whole[at] <= .5), "only idle cells are left out");
            skipped += part[at] != all[at];
        }
        require(skipped > 100 || root == under, "idle cells cost nothing");
    }
}

CIRCUIT_TEST("a set of levels keeps its members across words") {
    using server::LevelMask;
    auto levels = LevelMask::range(60, 130);
    levels.set(383);
    std::vector<int> found, runs;
    levels.each([&](int i) { found.push_back(i); });
    levels.runs([&](int first, int last) { runs.insert(runs.end(), {first, last}); });
    require(found.size() == 71 && found.front() == 60 && levels.front() == 60 && found.back() == 383, "members in order");
    require(runs == std::vector{60, 130, 383, 384}, "runs are joined at the edge of a word");
    const auto odd = levels.where([](int i) { return i % 2 != 0; });
    require(odd.test(61) && !odd.test(62) && odd.test(383) && !odd.test(59) && !levels.without(odd).test(61), "subsets");
    require(!LevelMask::range(7, 7).any() && LevelMask::range(0, 384).test(383), "bounds");
}

CIRCUIT_TEST("a filled column holds the pools that its cells resolve one by one") {
    const auto router = auth::Json::parse(R"({"initial_density_without_jaggedness":"lab:y","barrier":"lab:edge",
        "fluid_level_floodedness":"lab:under","fluid_level_spread":"lab:edge","lava":"lab:under","erosion":0,"depth":0})").value();
    const Resources functions{{"lab:y", height}, {"lab:edge", edge}, {"lab:under", binary("mul", "8", under)}};
    const server::Aquifer aquifer(router, functions, resources, 835017, {-64, 384}, 4, 8, 63, false);
    for (const contracts::ChunkPos pos : {contracts::ChunkPos{-1, 0}, {256, -1}}) {
        const auto cells = aquifer.fill(pos, std::vector<double>(384 * 256));
        const auto single = aquifer.cavity_probe(pos);
        std::array<int, 4> seen{};
        for (int i = 0; i < static_cast<int>(cells.size()); ++i) {
            const auto cell = cells[static_cast<std::size_t>(i)];
            ++seen[static_cast<std::size_t>(cell)];
            require(cell == single({pos.x * 16 + i % 16, -64 + i / 256, pos.z * 16 + i / 16 % 16}), "one cell alone");
        }
        require(seen[0] && seen[1] && seen[2] && seen[3], "air, walls and both fluids");
        // A wall depends on the density only where pools meet.
        const auto field = profile(binary("add", under, edge), {}, 835017, 4, 8).value();
        const auto ground = server::survey_ground(field, aquifer, pos);
        require(ground.local == aquifer.fill(pos, field.column(pos)), "the survey asks for all it needs");
    }
}

CIRCUIT_TEST("a gradient that ends inside a noise cell keeps the rounding of its last step") {
    // The sum at the end point can pass the constant above it: 1e-16 is solid.
    int thin{};
    for (int low = -30; low <= 30; ++low) for (int high = -30; high <= 30; ++high) {
        const double a = low / 10., b = high / 10., end = a + (b - a);
        if (end == b) continue;
        const auto text = [](int tenths) { return std::to_string(tenths / 10.); };
        const auto field = profile(binary("add", R"({"type":"y_clamped_gradient","from_y":0,"to_y":61,"from_value":)" + text(low) +
                                                 R"(,"to_value":)" + text(high) + "}", text(-high)), {}, 1, 4, 8).value();
        const auto whole = field.column({});
        const auto ground = field.ground({}, {});
        for (std::size_t i = 0; i < whole.size(); i += 256) require((whole[i] > 0.) == ground.solid[i], "the same side of zero");
        thin += whole[(61 + 64) * 256] > 0. && whole[(62 + 64) * 256] <= 0.;
    }
    require(thin > 0, "the last step alone is solid");
}

CIRCUIT_TEST("a sparse column tells the gap between the far islands") {
    const auto field = profile(unary("interpolated", binary("mul", "0.4", R"({"type":"end_islands"})")), {}, 1, 4, 8, {-64, 128}).value();
    server::BlockLevels wanted;
    wanted.fill(server::LevelMask::range(0, 128));
    const auto whole = field.column({23377, 0});
    require(std::ranges::count(whole, -1.) > 0 && std::ranges::equal(whole, std::span(field.sparse({23377, 0}, wanted, -.4, .4).get(), whole.size())),
            "no island has a density outside the range of islands");
}

CIRCUIT_TEST("the corners of a noise cell settle it where the largest octaves do not") {
    const auto terrain = R"({"type":"old_blended_noise","xz_scale":0.25,"y_scale":0.125,"xz_factor":80,"y_factor":160,"smear_scale_multiplier":8})";
    const auto slope = R"({"type":"y_clamped_gradient","from_y":-64,"to_y":320,"from_value":0.5,"to_value":-0.5})";
    const auto field = profile(unary("interpolated", binary("add", slope, terrain)), {}, 835017, 4, 8).value();
    for (int n = 0; n < 4; ++n) {
        const contracts::ChunkPos pos{n * 7, -n};
        const std::array columns{field.column(pos), field.column({pos.x + 1, pos.z}), field.column({pos.x, pos.z + 1}), field.column({pos.x + 1, pos.z + 1})};
        std::size_t mixed{};
        for (int y = 0; y < 384; y += 8) for (int z = 0; z < 16; z += 4) for (int x = 0; x < 16; x += 4) {
            int solid{}, known{};
            for (int i = 0; i < 8; ++i) {
                const int cx = x + (i & 1) * 4, cz = z + (i >> 1 & 1) * 4, cy = y + (i >> 2) * 8;
                if (cy == 384) continue; // above all blocks, and open
                solid += columns[static_cast<std::size_t>(cz / 16 * 2 + cx / 16)][static_cast<std::size_t>((cy * 16 + cz % 16) * 16 + cx % 16)] > 0.;
                ++known;
            }
            mixed += solid != 0 && solid != known;
        }
        require(mixed > 0 && field.ground(pos, {}).measured == mixed * 128, "only the cells at the surface have a value for each block");
    }
}
} // namespace
