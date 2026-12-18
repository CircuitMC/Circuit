// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/spatial_density.hpp"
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
                     R"({"type":"noise","xz_scale":1025,"y_scale":0,"noise":"lab:ridge"})",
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
} // namespace
