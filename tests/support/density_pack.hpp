// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "check.hpp"
#include <circuit/data/packs.hpp>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>

namespace circuit::test {

// Self-authored profiles with empty caves cut through the fill material.
struct DensityPack {
    std::filesystem::path root;
    std::map<std::string, std::string> files;
    static constexpr auto plains = "data/minecraft/worldgen/biome/plains.json";
    static constexpr auto preset = "data/lab/worldgen/world_preset/hollow.json";
    static constexpr auto settings = "data/lab/worldgen/noise_settings/hollow.json";
    static constexpr auto shape = "data/lab/worldgen/density_function/shape.json";
    static constexpr auto gradient = "data/lab/worldgen/density_function/y.json";

    DensityPack() {
        files["pack.mcmeta"] = R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"Layered shelves"}})";
        files[plains] = R"({
            "has_precipitation":false,"temperature":0.55,"downfall":0.35,
            "effects":{"fog_color":12322104,"sky_color":7988254,"water_color":2126451,"water_fog_color":1910341},
            "carvers":[],"spawners":{},"spawn_costs":{},"features":[[],[],[],[],[],[],[],[],[],[],[]]})";
        files[preset] = R"({"dimensions":{"minecraft:overworld":{"generator":{
            "type":"minecraft:noise","biome_source":{"type":"minecraft:fixed","biome":"minecraft:plains"},
            "settings":"lab:hollow"},"type":"minecraft:overworld"}}})";
        files[settings] = R"({
            "disable_mob_generation":true,"aquifers_enabled":false,"ore_veins_enabled":false,"legacy_random_source":false,
            "sea_level":-64,"noise":{"height":384,"min_y":-64,"size_horizontal":1,"size_vertical":2},
            "default_block":{"Name":"minecraft:stone"},"default_fluid":{"Name":"minecraft:water","Properties":{"level":"0"}},
            "noise_router":{"barrier":0,"fluid_level_floodedness":0,"fluid_level_spread":0,"lava":0,"temperature":0,
                "vegetation":0,"continents":0,"erosion":0,"depth":0,"ridges":0,"initial_density_without_jaggedness":0,
                "vein_toggle":0,"vein_ridged":0,"vein_gap":0,"final_density":"lab:shape"},
            "surface_rule":{"type":"minecraft:sequence","sequence":[]},"spawn_target":[]})";
        files[gradient] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":64,"from_value":-64,"to_value":64})";
        files[shape] = R"({"type":"minecraft:squeeze","argument":{"type":"minecraft:min",
            "argument1":{"type":"minecraft:interpolated","argument":{"type":"minecraft:range_choice","input":"lab:y",
                "min_inclusive":9,"max_exclusive":18,"when_in_range":-1,"when_out_of_range":1}},
            "argument2":{"type":"minecraft:min",
                "argument1":{"type":"minecraft:add","argument1":{"type":"minecraft:constant","argument":48},
                    "argument2":{"type":"minecraft:mul","argument1":-1,"argument2":"lab:y"}},
                "argument2":{"type":"minecraft:range_choice","input":"lab:y","min_inclusive":-23,"max_exclusive":-7,
                    "when_in_range":-1,"when_out_of_range":1}}}})";
        auto path = (std::filesystem::temp_directory_path() / "circuit-density-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "temporary density pack");
        root = path;
    }
    DensityPack(const DensityPack&) = delete;
    DensityPack& operator=(const DensityPack&) = delete;
    ~DensityPack() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }

    void replace(const char* key, std::string_view from, std::string_view to) {
        auto& s = files.at(key);
        const auto at = s.find(from);
        require(at != s.npos, "pack field to replace");
        s.replace(at, from.size(), to);
    }
    static constexpr auto ridge = "data/lab/worldgen/noise/ridge.json";

    void dimensions() {
        constexpr auto nether = "data/lab/worldgen/noise_settings/nether.json";
        constexpr auto end = "data/lab/worldgen/noise_settings/end.json";
        files["data/minecraft/worldgen/biome/nether_wastes.json"] = files[plains];
        files["data/minecraft/worldgen/biome/crimson_forest.json"] = files[plains];
        for (auto name : {"the_end", "end_highlands", "end_midlands", "end_barrens", "small_end_islands"})
            files[std::string("data/minecraft/worldgen/biome/") + name + ".json"] = files[plains];
        replace(preset, R"("type":"minecraft:overworld"}}})", R"("type":"minecraft:overworld"},
           "minecraft:the_nether":{"type":"minecraft:the_nether","generator":{
                "type":"minecraft:noise","settings":"lab:nether","biome_source":{"type":"minecraft:checkerboard",
                "scale":0,"biomes":["minecraft:nether_wastes","minecraft:crimson_forest"]}}},
           "minecraft:the_end":{"type":"minecraft:the_end","generator":{
                "type":"minecraft:noise","settings":"lab:end","biome_source":{"type":"minecraft:the_end"}}}}})");
        for (auto profile : {nether, end}) {
            files[profile] = files[settings];
            replace(profile, R"("sea_level":-64)", R"("sea_level":0)");
            replace(profile, R"("height":384,"min_y":-64)", R"("height":256,"min_y":0)");
        }
        replace(nether, "minecraft:stone", "minecraft:netherrack");
        replace(end, "minecraft:stone", "minecraft:end_stone");
        replace(end, R"("erosion":0)", R"("erosion":{"type":"minecraft:end_islands"})");
    }

    // Three distinct uses of the legacy source. Only the overworld uses
    // a named noise resource. The End paints the otherwise uniform fill.
    void legacy_dimensions() {
        constexpr auto nether = "data/lab/worldgen/noise_settings/nether.json";
        constexpr auto end = "data/lab/worldgen/noise_settings/end.json";
        replace(settings, R"("legacy_random_source":false)", R"("legacy_random_source":true)");
        dimensions();
        files[ridge] = R"({"firstOctave":-4,"amplitudes":[1,0,0.75]})";
        files[shape] = R"({"type":"minecraft:add",
            "argument1":{"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":192,"from_value":0.61,"to_value":-0.61},
            "argument2":{"type":"minecraft:noise","noise":"lab:ridge","xz_scale":1.25,"y_scale":0.625}})";
        for (auto key : {nether, end}) replace(key, R"("height":256)", R"("height":128)");
        replace(nether, R"("lab:shape")", R"({"type":"minecraft:add",
            "argument1":{"type":"minecraft:y_clamped_gradient","from_y":0,"to_y":128,"from_value":0.22,"to_value":-0.22},
            "argument2":{"type":"minecraft:interpolated","argument":{"type":"minecraft:old_blended_noise",
                "xz_scale":1.125,"y_scale":1.2,"xz_factor":55,"y_factor":80,"smear_scale_multiplier":3}}})");
        replace(end, R"("lab:shape")", R"({"type":"minecraft:y_clamped_gradient",
            "from_y":0,"to_y":120,"from_value":1,"to_value":-1})");
        replace(end, R"({"type":"minecraft:sequence","sequence":[]})", R"({"type":"minecraft:condition",
            "if_true":{"type":"minecraft:vertical_gradient","random_name":"lab:layers",
                "true_at_and_below":{"absolute":5},"false_at_and_above":{"absolute":53}},
            "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:glass"}}})");
    }
    void spatial() {
        files[ridge] = R"({"firstOctave":-3,"amplitudes":[1]})";
        files[gradient] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":319,"from_value":1.5,"to_value":-1.5})";
        files[shape] = R"({"type":"minecraft:squeeze","argument":{"type":"minecraft:add",
            "argument1":{"type":"minecraft:noise","noise":"lab:ridge","xz_scale":1,"y_scale":0},
            "argument2":"lab:y"}})";
        replace(settings, R"("size_vertical":2)", R"("size_vertical":1)");
    }

    void strata() {
        files["data/lab/worldgen/noise/border.json"] = R"({"firstOctave":-4,"amplitudes":[0,1,0.25,0,0]})";
        files["data/lab/worldgen/noise/grains.json"] = R"({"firstOctave":-5,"amplitudes":[1,0.25]})";
        files[gradient] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":319,"from_value":1.5,"to_value":-1.5})";
        files[shape] = R"({"type":"minecraft:squeeze","argument":{"type":"minecraft:interpolated",
            "argument":{"type":"minecraft:add","argument1":{"type":"minecraft:noise","noise":"lab:border",
                "xz_scale":0.625,"y_scale":0.75},"argument2":"lab:y"}}})";
        replace(settings, R"("size_vertical":2)", R"("size_vertical":1)");
        replace(settings, R"("sequence":[])", R"("sequence":[
            {"type":"minecraft:condition",
             "if_true":{"type":"minecraft:stone_depth","surface_type":"floor","offset":1,
                        "add_surface_depth":false,"secondary_depth_range":0},
             "then_run":{"type":"minecraft:sequence","sequence":[
                {"type":"minecraft:condition",
                 "if_true":{"type":"minecraft:noise_threshold","noise":"lab:grains","min_threshold":0.09,"max_threshold":0.38},
                 "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:obsidian"}}},
                {"type":"minecraft:condition",
                 "if_true":{"type":"minecraft:y_above","anchor":{"absolute":145},"surface_depth_multiplier":0,
                            "add_stone_depth":true},
                 "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:granite"}}},
                {"type":"minecraft:condition",
                 "if_true":{"type":"minecraft:not","invert":{"type":"minecraft:noise_threshold","noise":"lab:grains",
                            "min_threshold":-0.46,"max_threshold":0.04}},
                 "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:sandstone"}}}]}},
            {"type":"minecraft:condition",
             "if_true":{"type":"minecraft:stone_depth","surface_type":"ceiling","offset":2,
                        "add_surface_depth":false,"secondary_depth_range":0},
             "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:diorite"}}},
            {"type":"minecraft:condition",
             "if_true":{"type":"minecraft:not","invert":{"type":"minecraft:y_above","anchor":{"absolute":-44},
                        "surface_depth_multiplier":0,"add_stone_depth":false}},
             "then_run":{"type":"minecraft:block","result_state":{"Name":"minecraft:andesite"}}}])");
    }

    void terrace() {
        strata();
        files["data/lab/worldgen/density_function/axis.json"] =
            R"({"type":"minecraft:noise","noise":"lab:border","xz_scale":0.625,"y_scale":0.75})";
        files["data/lab/worldgen/density_function/minor.json"] =
            R"({"type":"minecraft:noise","noise":"lab:grains","xz_scale":0.9,"y_scale":0})";
        files[shape] = R"({"type":"minecraft:squeeze","argument":{"type":"minecraft:interpolated",
            "argument":{"type":"minecraft:add","argument1":"lab:y",
            "argument2":{"type":"minecraft:spline","spline":{"coordinate":"lab:axis","points":[
                {"location":-0.45,"value":-0.55,"derivative":0.25},
                {"location":-0.1,"derivative":0.85,"value":{"coordinate":"lab:minor","points":[
                    {"location":-0.5,"value":-0.15,"derivative":0.3},
                    {"location":0.65,"value":0.15,"derivative":-0.1}]}},
                {"location":0.4,"derivative":0.06,"value":{"coordinate":"lab:y","points":[
                    {"location":-0.8,"value":-0.55,"derivative":0.33},
                    {"location":0.05,"value":0.23,"derivative":0.7},
                    {"location":0.6,"value":0.9,"derivative":0.35}]}},
                {"location":0.6,"value":0.54,"derivative":1.1}]}}}}})";
    }

    static constexpr auto tree = "data/lab/worldgen/configured_feature/straight.json";
    static constexpr auto placement = "data/lab/worldgen/placed_feature/canopy.json";
    void forest() {
        replace(plains, "[[],[],[],[],[],[],[],[],[],[],[]]",
                R"([[],[],[],[],[],[],[],[],[],["lab:canopy"],[]])");
        files[placement] = R"({"feature":"lab:straight","placement":[{"type":"minecraft:in_square"},
            {"type":"minecraft:heightmap","heightmap":"WORLD_SURFACE_WG"}]})";
        files[tree] = R"({"type":"minecraft:tree","config":{
            "force_dirt":true,"ignore_vines":true,"decorators":[],
            "dirt_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:dirt"}},
            "trunk_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:birch_log",
                "Properties":{"axis":"y"}}},
            "foliage_provider":{"type":"minecraft:simple_state_provider","state":{"Name":"minecraft:oak_leaves",
                "Properties":{"distance":"7","persistent":"false","waterlogged":"false"}}},
            "foliage_placer":{"type":"minecraft:fancy_foliage_placer","radius":2,"offset":0,"height":3},
            "minimum_size":{"type":"minecraft:two_layers_feature_size","lower_size":0,"limit":1,"upper_size":1},
            "trunk_placer":{"type":"minecraft:straight_trunk_placer","base_height":5,"height_rand_b":2,"height_rand_a":3}
        }})";
    }

    void save() const {
        for (const auto& [file, content] : files) {
            std::filesystem::create_directories((root / file).parent_path());
            std::ofstream out(root / file);
            out << content;
            out.close();
            require(out.good(), "write generated test pack");
        }
    }
};

} // namespace circuit::test
