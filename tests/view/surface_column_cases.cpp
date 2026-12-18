// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../../src/server/surface_column.hpp"
#include "../support/density_pack.hpp"
#include <limits>

namespace {
using namespace circuit;
using test::DensityPack;
using test::require;

const std::string surface = R"({
    "type":"minecraft:sequence",
    "sequence":[
        {"type":"minecraft:condition",
         "if_true":{"type":"minecraft:biome","biome_is":["minecraft:forest"]},
         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:obsidian"}}},
        {"type":"minecraft:condition",
         "if_true":{"type":"minecraft:stone_depth","surface_type":"floor","offset":1,"add_surface_depth":false,"secondary_depth_range":0},
         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:granite"}}},
        {"type":"minecraft:condition",
         "if_true":{"type":"minecraft:stone_depth","surface_type":"ceiling","offset":1,"add_surface_depth":false,"secondary_depth_range":0},
         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:diorite"}}},
        {"type":"minecraft:condition",
         "if_true":{"type":"minecraft:y_above","anchor":{"below_top":285},"surface_depth_multiplier":0,"add_stone_depth":false},
         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:sandstone"}}},
        {"type":"minecraft:condition",
         "if_true":{"type":"minecraft:y_above","anchor":{"absolute":4},"surface_depth_multiplier":0,"add_stone_depth":false},
         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:calcite"}}},
        {"type":"minecraft:condition",
         "if_true":{"type":"minecraft:y_above","anchor":{"absolute":12},"surface_depth_multiplier":0,"add_stone_depth":true},
         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:andesite"}}},
        {"type":"minecraft:condition",
         "if_true":{"type":"minecraft:not","invert":{"type":"minecraft:y_above","anchor":{"above_bottom":24},"surface_depth_multiplier":0,"add_stone_depth":false}},
         "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:tuff"}}},
        {"type":"minecraft:condition",
         "if_true":{"type":"minecraft:water","offset":-1,"surface_depth_multiplier":0,"add_stone_depth":false},
         "then_run":{"type":"minecraft:condition","if_true":{"type":"minecraft:biome","biome_is":["minecraft:plains"]},"then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:blackstone"}}}}
    ]})";

CIRCUIT_TEST("layered surface rules preserve original floor and ceiling depths through two cavities") {
    DensityPack pack;
    pack.replace(pack.settings, R"({"type":"minecraft:sequence","sequence":[]})", surface);
    pack.save();
    const gameplay::FlatLayers expected{
        {"minecraft:diorite", 2}, {"minecraft:tuff", 22}, {"minecraft:blackstone", 15}, {"minecraft:granite", 2},
        {"minecraft:air", 16}, {"minecraft:diorite", 2}, {"minecraft:andesite", 9}, {"minecraft:calcite", 6},
        {"minecraft:granite", 2}, {"minecraft:air", 9}, {"minecraft:diorite", 2}, {"minecraft:calcite", 11},
        {"minecraft:sandstone", 12}, {"minecraft:granite", 2}};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(game);
        const auto stack = data::DataPacks::load(bundle, {{}, {pack.root}}, {}).value();
        const auto layers = server::read_density_preset(bundle, stack, "lab:hollow");
        require(layers && *layers == expected, "first matching rule wins on every solid cell and no air cell");
    }
}

CIRCUIT_TEST("layered surface rules fall through a false nested condition without losing the original fill") {
    const auto& bundle = **contracts::BundleRegistry::select_for_simulation("java-1.21.4");
    std::vector<double> samples(bundle.world.height);
    samples[0] = samples[1] = samples[3] = 1.;
    const auto test = auth::Json::parse(R"({
        "type":"minecraft:sequence","sequence":[
            {"type":"minecraft:condition","if_true":{"type":"minecraft:biome","biome_is":["minecraft:plains"]},
              "then_run":{"type":"minecraft:sequence","sequence":[]}},
            {"type":"minecraft:condition","if_true":{"type":"minecraft:stone_depth","surface_type":"floor",
              "offset":0,"add_surface_depth":false,"secondary_depth_range":0},
              "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:glass"}}},
            {"type":"minecraft:condition","if_true":{"type":"minecraft:stone_depth","surface_type":"ceiling",
              "offset":-1,"add_surface_depth":false,"secondary_depth_range":0},
              "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:obsidian"}}}
        ]})").value();
    auto actual = server::surface_column(bundle, test, "minecraft:stone", samples);
    const gameplay::FlatLayers expected{
        {"minecraft:stone", 1}, {"minecraft:glass", 1}, {"minecraft:air", 1}, {"minecraft:glass", 1}};
    require(actual && *actual == expected, "nested rules never fill the cavity");
    samples.front() = std::numeric_limits<double>::quiet_NaN();
    require(!server::surface_column(bundle, test, "minecraft:stone", samples), "invalid input samples");
    samples.clear();
    require(!server::surface_column(bundle, test, "minecraft:stone", samples), "missing input samples");
}

CIRCUIT_TEST("layered surface rules reject spatial work and invalid states even after a complete replacement") {
    const auto& bundle = **contracts::BundleRegistry::select_for_simulation("java-1.21.8");
    std::vector<double> samples(bundle.world.height);
    samples[1] = 1.;
    const auto invalid = [&](const std::string& node) {
        const auto text = R"({"type":"minecraft:sequence","sequence":[)"
                          R"({"type":"minecraft:block","result_state":{"Name":"minecraft:stone"}},)" + node + "]}";
        const auto parsed = auth::Json::parse(text).value();
        require(!server::surface_column(bundle, parsed, "minecraft:stone", samples), node);
    };
    invalid(R"({"type":"minecraft:badlands"})");
    invalid(R"({"type":"minecraft:block","result_state":{"Name":"minecraft:sand"}})");
    invalid(R"({"type":"minecraft:block","result_state":{"Name":"minecraft:stone","Properties":{}}})");
    const auto reject = [&](const std::string& test) {
        invalid(R"({"type":"minecraft:condition","if_true":)" + test +
                R"(,"then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:obsidian"}}})");
    };
    reject(R"({"type":"minecraft:stone_depth","surface_type":"floor","offset":1,"add_surface_depth":true,"secondary_depth_range":0})");
    reject(R"({"type":"minecraft:stone_depth","surface_type":"floor","offset":1,"add_surface_depth":false,"secondary_depth_range":2})");
    reject(R"({"type":"minecraft:y_above","anchor":{"absolute":0},"surface_depth_multiplier":1,"add_stone_depth":false})");
    reject(R"({"type":"minecraft:y_above","anchor":{"invalid":0},"surface_depth_multiplier":0,"add_stone_depth":false})");
    reject(R"({"type":"minecraft:water","offset":0,"surface_depth_multiplier":0,"add_stone_depth":1})");
    reject(R"({"type":"minecraft:biome","biome_is":["minecraft:absent"]})");
    reject(R"({"type":"minecraft:not","invert":{"type":"minecraft:steep"}})");
    reject(R"({"type":"minecraft:vertical_gradient"})");
}
} // namespace
