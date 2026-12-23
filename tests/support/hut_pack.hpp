// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ship_pack.hpp"

namespace circuit::test::hut_sample {
using namespace contracts;
using ship_sample::coordinates;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
enum class Mode { cabin, supplied, blocked, no_floor, other_mob, no_creatures };

inline void populate(DensityPack& pack, const VersionBundle& bundle, Mode mode = Mode::cabin,
                     bool tagged = true, int sea = -64) {
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":160,
        "from_value":1,"to_value":-1})";
    if (sea != -64) pack.replace(pack.settings, R"("sea_level":-64)", std::string(R"("sea_level":)") + std::to_string(sea));
    pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
    auto& record = pack.files[jigsaw::frame];
    record = R"({"type":"minecraft:swamp_hut","step":"surface_structures",
        "biomes":"minecraft:plains","spawn_overrides":{"monster":{"bounding_box":"piece",
        "spawns":[{"type":"minecraft:witch","weight":1,"minCount":1,"maxCount":1}]}}})";
    if (mode != Mode::no_creatures) {
        record.resize(record.size()-2);
        record += R"(,"creature":{"bounding_box":"piece",
            "spawns":[{"type":"minecraft:cat","weight":1,"minCount":1,"maxCount":1}]}}})";
    }
    if (mode == Mode::other_mob) pack.replace(jigsaw::frame, "minecraft:cat", "minecraft:cow");
    if (tagged) pack.files["data/minecraft/tags/worldgen/structure/cats_spawn_as_black.json"] =
        R"({"values":["lab:frame"]})";
    pack.files["data/lab/worldgen/structure_set/frame.json"] =
        R"({"structures":[{"structure":"lab:frame","weight":1}],"placement":{"type":"minecraft:random_spread",)"
        R"("spacing":2,"separation":1,"salt":14357620}})";
    pack.save();
    if (mode != Mode::supplied && mode != Mode::blocked && mode != Mode::no_floor) return;

    // An operator template with only a floor tile and the two headroom cells.
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(bundle.data_version));
    root.set("size", coordinates(7,7,9));
    auto palette = Tag::list(TagType::compound);
    auto blocks = Tag::list(TagType::compound);
    for (const auto* name : {"minecraft:diamond_block","minecraft:air"})
        palette.push(Tag::compound()).set("Name", Tag::string(name));
    for (int y = mode == Mode::no_floor ? 2 : 1; y <= 3; ++y) {
        auto& cell = blocks.push(Tag::compound());
        cell.set("pos", coordinates(2,y,3));
        cell.set("state", Tag::int_(y == 1 || (y == 3 && mode == Mode::blocked) ? 0 : 1));
    }
    root.set("palette", std::move(palette));
    root.set("blocks", std::move(blocks));
    jigsaw::save(pack, "data/lab/structure/frame.nbt", root);
}
} // namespace circuit::test::hut_sample
