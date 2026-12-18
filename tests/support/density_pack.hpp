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

    void spatial() {
        files[ridge] = R"({"firstOctave":-3,"amplitudes":[1]})";
        files[gradient] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":319,"from_value":1.5,"to_value":-1.5})";
        files[shape] = R"({"type":"minecraft:squeeze","argument":{"type":"minecraft:add",
            "argument1":{"type":"minecraft:noise","noise":"lab:ridge","xz_scale":1,"y_scale":0},
            "argument2":"lab:y"}})";
        replace(settings, R"("size_vertical":2)", R"("size_vertical":1)");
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
