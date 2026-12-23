// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ship_pack.hpp"

namespace circuit::test::igloo_sample {
using namespace contracts;
using ship_sample::coordinates;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

enum class Mode { solid, open, ladder, missing, furnace, occupied, wrong_extent, bad_marker };

// Synthetic measuring instruments. A glass tile at the pivot shows
// whether the surface pass sealed the shaft. Only the cellar has a chest.
inline void populate(DensityPack& pack, const VersionBundle& bundle, Mode mode = Mode::solid, int sea = -64) {
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":160,
        "from_value":1,"to_value":-1})";
    if (sea != -64) pack.replace(pack.settings, R"("sea_level":-64)", std::string(R"("sea_level":)") + std::to_string(sea));
    pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
    pack.files[jigsaw::frame] = R"({"type":"minecraft:igloo","step":"surface_structures",
        "biomes":"minecraft:plains","spawn_overrides":{}})";
    pack.files["data/lab/worldgen/structure_set/frame.json"] =
        R"({"structures":[{"structure":"lab:frame","weight":1}],"placement":{"type":"minecraft:random_spread",)"
        R"("spacing":2,"separation":1,"salt":14357618}})";
    pack.save();
    const auto section = [&](std::string name, int width, int height, int depth) {
        auto root = Tag::compound();
        root.set("DataVersion", Tag::int_(bundle.data_version));
        root.set("size", coordinates(width,height,depth));
        auto palette = Tag::list(TagType::compound);
        auto blocks = Tag::list(TagType::compound);
        const auto material = [&](std::string id) -> Tag& {
            auto item = Tag::compound();
            item.set("Name", Tag::string("minecraft:" + id));
            return palette.push(std::move(item));
        };
        const auto cell = [&](int x, int y, int z, int index) -> Tag& {
            auto value = Tag::compound();
            value.set("pos", coordinates(x,y,z));
            value.set("state", Tag::int_(index));
            return blocks.push(std::move(value));
        };
        material("gold_block");
        cell(0,height-1,0,0);
        if (name == "top") {
            material("lime_stained_glass");
            cell(3,0,5,1);
            if (mode == Mode::furnace) {
                auto& props = material("furnace").set("Properties", Tag::compound());
                props.set("lit", Tag::string("false"));
                props.set("facing", Tag::string("north"));
                auto& oven = cell(3,1,5,2).set("nbt", Tag::compound());
                oven.set("id", Tag::string("minecraft:furnace"));
                oven.set("RecipesUsed", Tag::compound());
                oven.set("Items", Tag::list(TagType::end));
                for (const auto key : {"lit_time_remaining","lit_total_time","cooking_time_spent","cooking_total_time"})
                    oven.set(key, Tag::short_(0));
            }
        } else if (name == "middle") {
            if (mode == Mode::open) material("air");
            else if (mode == Mode::ladder) {
                auto& rung = material("ladder").set("Properties", Tag::compound());
                rung.set("waterlogged", Tag::string("false"));
                rung.set("facing", Tag::string("north"));
                cell(1,2,2,0);
            } else material("stone");
            cell(1,2,1,1);
        } else {
            auto& chest = material("chest").set("Properties", Tag::compound());
            chest.set("facing", Tag::string("east"));
            chest.set("type", Tag::string("single"));
            chest.set("waterlogged", Tag::string("false"));
            material("structure_block").set("Properties", Tag::compound()).set("mode", Tag::string("data"));
            auto& box = cell(1,1,2,1).set("nbt", Tag::compound());
            box.set("id", Tag::string("minecraft:chest"));
            box.set("Items", Tag::list(TagType::end));
            auto& data = cell(1,2,2,2).set("nbt", Tag::compound());
            data.set("id", Tag::string("minecraft:structure_block"));
            data.set("mode", Tag::string("DATA"));
            data.set("metadata", Tag::string(mode == Mode::bad_marker ? "map_chest" : "chest"));
            if (mode == Mode::occupied) {
                auto entities = Tag::list(TagType::compound);
                entities.push(Tag::compound()).set("unknown", Tag::long_(42));
                root.set("entities", std::move(entities));
            }
        }
        root.set("palette", std::move(palette));
        root.set("blocks", std::move(blocks));
        jigsaw::save(pack, "data/minecraft/structure/igloo/" + name + ".nbt", root);
    };
    section("top", 7,5,8);
    if (mode != Mode::missing) section("middle", 3,3,3);
    section("bottom", mode == Mode::wrong_extent ? 6 : 7,6,9);
}
} // namespace circuit::test::igloo_sample
