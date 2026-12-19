// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <cmath>
#include <string_view>

namespace {
using namespace circuit;
using test::require;
using Functions = std::map<std::string, std::string>;
using Results = std::expected<std::vector<double>, std::string>;
constexpr contracts::WorldShape heights{-64, 384};

Results run(std::string_view input, const Functions& definitions = {}, int cell = 8,
            contracts::WorldShape shape = heights) {
    return server::vertical_density(auth::Json::parse(input).value(), definitions, shape, cell);
}

const std::string ramp =
    R"({"type":"minecraft:y_clamped_gradient","from_y":-32,"to_y":32,"from_value":-32,"to_value":32})";

CIRCUIT_TEST("vertical density evaluates clamped gradients and half-open choices at negative and positive boundaries") {
    const Functions definitions{
        {"circuit:ramp", ramp}, {"minecraft:inside", R"({"type":"constant","argument":3})"},
        {"circuit:band", R"({"type":"minecraft:range_choice","input":"circuit:ramp","min_inclusive":-14,"max_exclusive":9,)"
                         R"("when_in_range":"inside","when_out_of_range":-2})"}};
    const auto band = run(R"("circuit:band")", definitions).value();
    const auto y = run(ramp).value();
    require(band.size() == 384 && y.size() == 384, "one sample for every legal block height");
    for (int i = -64; i < 320; ++i) {
        require(y[i + 64] == std::clamp(i, -32, 32), "bottom, exact endpoints, slope and top");
        require(band[i + 64] == (i >= -14 && i < 9 ? 3 : -2), "include the lower limit only");
    }
}

CIRCUIT_TEST("vertical density combines shared functions and interpolates across section boundaries") {
    const Functions definitions{
        {"circuit:ramp", ramp},
        {"minecraft:step", R"({"type":"range_choice","input":"circuit:ramp","min_inclusive":-19,"max_exclusive":20,)"
                           R"("when_in_range":1,"when_out_of_range":-1})"},
        {"minecraft:blend", R"({"type":"interpolated","argument":"step"})"},
        {"minecraft:slope", R"({"type":"add","argument1":{"type":"mul","argument1":"blend","argument2":2},"argument2":-1})"},
        {"minecraft:tail", R"({"type":"y_clamped_gradient","from_y":312,"to_y":320,"from_value":0,"to_value":1})"}};
    for (int cell : {4, 8, 16}) {
        const auto a = run(R"({"type":"cache_all_in_cell","argument":{"type":"cache_once","argument":"slope"}})",
                           definitions, cell).value();
        require(a[0] == -3 && a[64] == 1 && a[383] == -3, "repeated values and open space");
        const auto tail = run(R"({"type":"interpolated","argument":"tail"})", definitions, cell).value();
        require(tail.back() == (cell == 16 ? .9375 : .875),
                "upper cell uses the sample above the last block");
    }
    const auto samples = run(R"("blend")", definitions).value();
    require(samples[64 - 24] == -1 && samples[64 - 20] == 0 && samples[64 - 19] == .25 &&
            samples[64 - 16] == 1 && samples[64 + 20] == 0, "interpolate after evaluating both endpoints");
}

CIRCUIT_TEST("vertical density applies arithmetic to the full signed height range") {
    const Functions defs{
        {"minecraft:ramp", ramp},
        {"minecraft:u", R"({"type":"clamp","input":"ramp","min":-2,"max":2})"},
        {"minecraft:v", R"({"type":"min","argument1":"u","argument2":{"type":"max","argument1":"u","argument2":0}})"}};
    for (std::string op : {"half_negative", "quarter_negative", "abs", "square", "cube", "squeeze"}) {
        const auto v = run("{\"type\":\"minecraft:" + op + "\",\"argument\":\"v\"}", defs).value();
        for (int y = -64; y < 320; ++y) {
            const double x = std::clamp(y, -2, 2);
            const double sat = std::clamp(x, -1., 1.);
            const double expected = op == "half_negative" ? (x < 0. ? x / 2 : x)
                                  : op == "quarter_negative" ? (x < 0. ? x / 4 : x)
                                  : op == "abs" ? std::abs(x)
                                  : op == "square" ? x * x
                                  : op == "cube" ? x * x * x : .5 * sat - sat * sat * sat / 24.;
            require(v[y + 64] == expected, "unary operator preserves the sign and clamp semantics");
        }
    }
}

CIRCUIT_TEST("vertical density rejects lossy fallbacks, duplicate fields and invalid sampling geometry") {
    for (auto bad : {R"(null)", R"([])", R"(true)", R"("missing")", R"("foo:../x")", R"("foo:/a")",
                     R"("foo:bar/")", R"("foo::bad")", R"("foo:b//x")", R"(":x")", R"(1000001)", R"(-1000001)",
                     R"({"type":"clamp","input":0,"min":1,"max":-1})", R"({"type":"noise","argument":1})",
                     R"({"type":"add","argument1":2,"argument1":3})", R"({"type":"constant","argument":4,"ignored":7})",
                     R"({"type":"y_clamped_gradient","from_y":0.5,"to_y":1,"from_value":2,"to_value":3})",
                     R"({"type":"y_clamped_gradient","from_y":0,"to_y":0,"from_value":1,"to_value":0})",
                     R"({"type":"cache_2d","argument":1})",
                     R"({"type":"range_choice","input":0,"min_inclusive":0,"max_exclusive":1,"when_in_range":1,"when_out_of_range":"missing"})"})
        require(!run(bad, {{"foo:../x", "5"}, {"foo:/a", "7"}}), "unknown or malformed graphs must be rejected");
    for (auto cell : {-1, 0, 3, 12, 20}) require(!run("0", {}, cell), "align the sample boundaries");
    for (auto shape : {contracts::WorldShape{-63, 384}, {0, 0}, {-64, 17}, {0, -16}, {INT32_MIN, 16}, {0, INT32_MAX}})
        require(!run("0", {}, 8, shape), "reject invalid dimensions before allocating");
}

CIRCUIT_TEST("vertical density references share work but reject cycles and resource exhaustion") {
    Functions defs{{"minecraft:a", R"("b")"}, {"minecraft:b", R"("a")"}};
    require(!run(R"("a")", defs), "aliases must be acyclic");
    defs["minecraft:a"] = "{";
    require(!run(R"("b")", defs), "a broken named definition fails resolution");
    defs["minecraft:a"] = std::string(1024 * 1024, ' ') + "1";
    require(!run(R"("b")", defs), "charge for the complete source text");
    defs.clear();
    defs["minecraft:0"] = "1";
    for (int i = 1; i <= 65; ++i) {
        const auto previous = "\"" + std::to_string(i - 1) + "\"";
        defs["minecraft:" + std::to_string(i)] =
            "{\"type\":\"add\",\"argument1\":" + previous + ",\"argument2\":" + previous + "}";
    }
    const auto repeated = run(R"("25")", defs).value();
    require(repeated[128] == 33554432., "shared subexpressions do not expand exponentially");
    require(!run(R"("65")", defs), "named dependencies also count towards depth");
    defs["minecraft:0"] = "1000000";
    for (int i = 1; i < 10; ++i)
        defs["minecraft:" + std::to_string(i)] = "{\"type\":\"cube\",\"argument\":\"" + std::to_string(i - 1) + "\"}";
    require(!run(R"("9")", defs), "non-finite intermediate samples are never terrain");
}

CIRCUIT_TEST("new vertical profiles pass densities through without structure or old terrain contributions") {
    const Functions defs{
        {"lab:source", ramp},
        {"lab:profile", R"({"type":"blend_density","argument":"lab:source"})"},
        {"lab:scale", R"({"type":"mul","argument1":"lab:profile","argument2":{"type":"blend_alpha"}})"},
        {"lab:extra", R"({"type":"add","argument1":{"type":"beardifier"},"argument2":{"type":"blend_offset"}})"}};
    const auto sample = run(R"({"type":"add","argument1":"lab:scale","argument2":"lab:extra"})", defs);
    require(sample && *sample == run(ramp).value(), "all vertical samples including negative heights");
    require(!run(R"({"type":"blend_density","input":1})") && !run(R"({"type":"blend_alpha","input":0})") &&
            !run(R"({"type":"blend_density","argument":"lab:loop"})",
                 {{"lab:loop", R"({"type":"blend_density","argument":"lab:loop"})"}}),
            "check arity, names and cycles even for a pass-through expression");
}
} // namespace
