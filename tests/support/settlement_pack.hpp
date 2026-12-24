// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "trial_pack.hpp"

namespace circuit::test::settlement_sample {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using ship_sample::coordinates;
using trial_sample::Pattern;
inline constexpr auto rules = "data/lab/worldgen/processor_list/test.json";
inline constexpr auto placed = "data/lab/worldgen/placed_feature/flower.json";
inline constexpr auto configured = "data/lab/worldgen/configured_feature/blossom.json";
inline constexpr auto road = "data/lab/worldgen/template_pool/road.json";

// This seed turns the authored root toward negative Z. The origin
// and its northern neighbour therefore hold different parts of one start.
inline auto terrain(const DensityPack& pack, const VersionBundle& bundle, std::uint64_t seed = 3523) {
    return server::read_spatial_preset(bundle,jigsaw::load(bundle,pack),"lab:hollow",seed,
                                       true,gameplay::ClimateTies::column,true);
}

inline void base(DensityPack& pack, int height, bool water = false) {
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":160,
        "from_value":1,"to_value":-1})";
    if (water) pack.replace(pack.settings,R"("sea_level":-64)",R"("sea_level":73)");
    pack.replace(pack.settings,R"("size_vertical":2)",R"("size_vertical":1)");
    pack.files[jigsaw::frame] = std::string(R"({"type":"minecraft:jigsaw","step":"surface_structures",
        "biomes":"minecraft:plains","spawn_overrides":{},"start_pool":"lab:frame","size":6,
        "use_expansion_hack":true,"max_distance_from_center":80,"start_height":{"absolute":)") +
        std::to_string(height) + "}}";
    pack.files["data/lab/worldgen/structure_set/frame.json"] = R"({"structures":[
        {"structure":"lab:frame","weight":1}],"placement":{"type":"minecraft:random_spread",
        "spacing":5,"separation":4,"salt":94251327}})";
    pack.files[jigsaw::pool_name] = R"({"fallback":"minecraft:empty","elements":[{"weight":1,"element":{
        "element_type":"minecraft:legacy_single_pool_element","location":"lab:sample",
        "processors":[],"projection":"rigid"}}]})";
}

inline void eroded(DensityPack& pack, const VersionBundle& version) {
    base(pack,41);
    pack.replace(jigsaw::pool_name,R"("processors":[])",R"("processors":"lab:test")");
    pack.files[rules] = R"({"processors":[{"processor_type":"minecraft:block_rot","integrity":0.65}]})";
    pack.save();
    Pattern part;
    for (int i=0; i<16; ++i) for (int j=0; j<16; ++j) part.add({i,0,j},"obsidian",{});
    part.save(pack,version,"sample",{16,1,16});
}

inline void district(DensityPack& pack, const VersionBundle& version) {
    base(pack,48);
    pack.files[jigsaw::pool_name] = R"({"fallback":"minecraft:empty","elements":[{"weight":1,"element":{
        "element_type":"minecraft:list_pool_element","projection":"rigid","elements":[
        {"element_type":"minecraft:legacy_single_pool_element","location":"lab:sample",
         "processors":[],"projection":"rigid"},
        {"element_type":"minecraft:legacy_single_pool_element","location":"lab:cover",
         "processors":"lab:test","projection":"rigid"}]}}]})";
    pack.files[road] = R"({"fallback":"minecraft:empty","elements":[{"weight":1,"element":{
        "element_type":"minecraft:legacy_single_pool_element","location":"lab:street",
        "processors":[],"projection":"terrain_matching"}}]})";
    pack.files["data/lab/worldgen/template_pool/garden.json"] = R"({"fallback":"minecraft:empty",
        "elements":[{"weight":1,"element":{"element_type":"minecraft:feature_pool_element",
        "projection":"rigid","feature":"lab:flower"}}]})";
    pack.files[placed] = R"({"feature":"lab:blossom","placement":[]})";
    pack.files[configured] = R"({"type":"minecraft:simple_block","config":{"to_place":{
        "type":"minecraft:simple_state_provider","state":{"Name":"minecraft:lapis_block"}}}})";
    pack.files[rules] = R"({"processors":[{"processor_type":"minecraft:rule","rules":[{
        "input_predicate":{"predicate_type":"minecraft:block_match","block":"minecraft:gold_block"},
        "location_predicate":{"predicate_type":"minecraft:block_match","block":"minecraft:iron_block"},
        "output_state":{"Name":"minecraft:diamond_block"}}]}]})";
    pack.save();
    Pattern main;
    main.add({0,0,0},"iron_block",{});
    main.add({1,0,0},"gold_block",{});
    main.port({6,2,3},"east_up","lab:road","minecraft:stone_bricks");
    auto flower = Tag::compound();
    flower.set("id",Tag::string("minecraft:jigsaw"));
    flower.set("name",Tag::string("lab:seed"));
    flower.set("target",Tag::string("minecraft:bottom"));
    flower.set("pool",Tag::string("lab:garden"));
    flower.set("joint",Tag::string("rollable"));
    flower.set("final_state",Tag::string("minecraft:stone_bricks"));
    main.add({2,3,2},"jigsaw",{{"orientation","up_north"}},std::move(flower));
    main.save(pack,version,"sample",{7,4,7});
    Pattern cover;
    cover.add({0,0,0},"gold_block",{});
    cover.add({1,0,0},"air",{});
    cover.save(pack,version,"cover",{2,1,1});
    Pattern lane;
    lane.port({0,1,1},"west_up","minecraft:empty","minecraft:obsidian");
    lane.add({4,1,1},"mossy_stone_bricks",{});
    lane.save(pack,version,"street",{9,4,3});
}
} // namespace circuit::test::settlement_sample
