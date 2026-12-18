// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/surface_column.hpp"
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
} // namespace
