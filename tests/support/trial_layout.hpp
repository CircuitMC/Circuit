// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "trial_pack.hpp"

namespace circuit::test::trial_sample {
inline constexpr auto operator_rules = "data/lab/worldgen/processor_list/bulbs.json";
inline constexpr auto gate = "data/lab/tags/block/preserve.json";

inline void pool(DensityPack& pack, std::string name, std::string file, bool process = false) {
    auto& json = pack.files["data/lab/worldgen/template_pool/" + name + ".json"];
    json = R"({"fallback":"minecraft:empty","elements":[{"weight":1,"element":{
        "element_type":"minecraft:single_pool_element","projection":"rigid","location":"lab:)" +
        file + R"(","processors":)" + (process ? R"("lab:bulbs")" : "[]") + "}}]}";
}

inline void configure(DensityPack& pack, bool variable, int spacing = 2) {
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":160,
        "from_value":1,"to_value":-1})";
    pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
    pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files.at(pack.plains);
    pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
        R"({"type":"minecraft:checkerboard","scale":0,"biomes":["minecraft:plains","minecraft:desert"]})");
    auto& definition = pack.files[jigsaw::frame];
    definition = R"({"type":"minecraft:jigsaw","step":"underground_structures",
        "biomes":["minecraft:plains","minecraft:desert"],"terrain_adaptation":"encapsulate",
        "spawn_overrides":{"monster":{"bounding_box":"piece","spawns":[]}},
        "dimension_padding":10,"liquid_settings":"ignore_waterlogging",
        "size":20,"start_pool":"lab:sample","max_distance_from_center":116,
        "use_expansion_hack":false,"start_height":)";
    definition += variable ?
        R"({"type":"minecraft:uniform","min_inclusive":{"absolute":-40},"max_inclusive":{"absolute":-20}},
        "pool_aliases":[{"type":"minecraft:random","alias":"lab:append","targets":[
            {"weight":1,"data":"lab:outside"},{"weight":2,"data":"lab:outside2"}]}]})" :
        R"({"absolute":2}})";
    pack.files["data/lab/worldgen/structure_set/frame.json"] =
        R"({"structures":[{"structure":"lab:frame","weight":1}],"placement":{"type":"minecraft:random_spread","spacing":)" +
        std::to_string(spacing) + R"(,"separation":)" + std::to_string(spacing-1) + R"(,"salt":94251327}})";
}

inline void chest(Pattern& room, contracts::BlockPos p) {
    room.add(p,"chest",{{"facing","north"},{"waterlogged","false"},{"type","single"}},
        table("chest","minecraft:chests/trial_chambers/supply"));
}

// Authored connectors exercise vertical, interior and exterior volumes
// in a fixed order, with a separate stream selecting the outer material.
inline void layout(DensityPack& pack, const contracts::VersionBundle& bundle, bool variable) {
    configure(pack, variable);
    for (const auto* name : {"sample","cap","base","detail","outside","outside2"}) pool(pack,name,name);
    if (!variable) pool(pack,"append","outside");
    pack.save();
    Pattern start;
    start.port({4,6,4},"up_north","lab:cap","minecraft:gold_block","aligned",3);
    start.port({2,0,2},"down_south","lab:base","minecraft:gold_block","rollable",2);
    start.port({1,1,1},"east_up","lab:detail","minecraft:gold_block","aligned",1,3);
    start.port({8,2,4},"east_up","lab:append","minecraft:gold_block");
    start.add({0,1,8},"lime_concrete",{});
    chest(start,{4,1,4});
    start.save(pack,bundle,"sample",{9,7,9});
    Pattern cap, base, detail;
    cap.port({1,0,1},"down_west","minecraft:empty","minecraft:gold_block");
    cap.add({0,2,2},"diamond_block",{});
    cap.save(pack,bundle,"cap",{3,3,3});
    base.port({1,1,1},"up_east","minecraft:empty","minecraft:gold_block");
    base.add({0,0,2},"redstone_block",{});
    base.save(pack,bundle,"base",{3,2,3});
    detail.port({0,0,0},"west_up","minecraft:empty","minecraft:gold_block");
    detail.add({1,1,1},"tuff_bricks",{});
    detail.save(pack,bundle,"detail",{2,2,2});
    for (bool alternative : {false,true}) {
        Pattern piece;
        piece.port({0,1,1},"west_up","minecraft:empty","minecraft:gold_block");
        piece.add({2,0,2},alternative ? "diamond_block" : "stone",{});
        piece.save(pack,bundle,alternative ? "outside2" : "outside",{3,3,3});
    }
}
} // namespace circuit::test::trial_sample
