// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ship_pack.hpp"

namespace circuit::test::ruin_sample {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using gameplay::ColumnStructures;
inline constexpr ChunkPos owner{0,1}, east{1,0}, gap{-2,0}, left{-1,1}, outer{-2,1};

// The original probe has a four by five bed and seven elevated markers.
// Two DATA cells test clipping on opposite sides of a column boundary.
inline Tag geometry(const VersionBundle& bundle, bool cold, bool big, bool markers,
                    std::string_view second = "drowned") {
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(bundle.data_version));
    root.set("size", big ? ship_sample::coordinates(16,16,16) : ship_sample::coordinates(6,7,7));
    root.set("entities", Tag::list(TagType::end));
    auto palette = Tag::list(TagType::compound);
    const auto material = [&](std::string_view name) -> Tag& {
        auto item = Tag::compound();
        item.set("Name", Tag::string("minecraft:" + std::string(name)));
        return palette.push(std::move(item));
    };
    material("diamond_block");
    material(cold ? "gravel" : "sand");
    material("iron_block");
    material("structure_block").set("Properties", Tag::compound()).set("mode", Tag::string("data"));
    root.set("palette", std::move(palette));
    auto cells = Tag::list(TagType::compound);
    const auto add = [&](int x, int y, int z, int key) -> Tag& {
        auto item = Tag::compound();
        item.set("pos", ship_sample::coordinates(x,y,z));
        item.set("state", Tag::int_(key));
        return cells.push(std::move(item));
    };
    for (int z = 1; z <= 5; ++z) for (int x = 1; x <= 4; ++x) add(x,0,z,1);
    constexpr std::pair<int,int> corners[]{{0,0},{1,1},{4,1},{0,6},{5,6},{4,4},{1,4}};
    for (auto [x,z] : corners) add(x,3,z,0);
    if (markers) {
        add(2,3,2,2);
        const auto label = [&](int x, int z, std::string_view text) {
            auto& n = add(x,1,z,3).set("nbt", Tag::compound());
            n.set("id", Tag::string("minecraft:structure_block"));
            n.set("mode", Tag::string("DATA"));
            n.set("metadata", Tag::string(std::string(text)));
        };
        label(1,2,"chest");
        label(3,4,second);
    }
    root.set("blocks", std::move(cells));
    return root;
}

inline void write(DensityPack& pack, const VersionBundle& bundle, bool cold) {
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":160,
        "from_value":1,"to_value":-1})";
    if (cold) pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":60)");
    pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
    pack.files[jigsaw::frame] = std::string(
        R"({"type":"minecraft:ocean_ruin","step":"surface_structures","biomes":"minecraft:plains",)"
        R"("spawn_overrides":{},"cluster_probability":1,"large_probability":1,"biome_temp":)") +
        (cold ? R"("cold"})" : R"("warm"})");
    pack.files["data/lab/worldgen/structure_set/frame.json"] =
        R"({"structures":[{"structure":"lab:frame","weight":1}],"placement":{"type":"minecraft:random_spread",)"
        R"("spacing":6,"separation":4,"salt":14357621}})";
    pack.save();
    for (std::string name : {"warm", "brick", "cracked", "mossy"}) {
        if ((name == "warm") == cold) continue;
        for (int i = 1; i <= 12; ++i) {
            const bool big = i > 8;
            const int suffix = !big ? i : !cold ? i - 5 : i == 12 ? 8 : i - 8;
            const auto path = std::string("data/minecraft/structure/underwater_ruin/") +
                (big ? "big_" : "") + name + "_" + std::to_string(suffix) + ".nbt";
            jigsaw::save(pack, path, geometry(bundle, cold, big, !cold || name == "brick"));
        }
    }
}

inline std::vector<int> levels(const ColumnStructures& index) {
    const auto* frame = index.start("lab:frame");
    require(frame && frame->valid(), "expected ocean ruin cluster");
    std::vector<int> phases;
    for (const auto& piece : frame->pieces) {
        require(piece.id == "minecraft:orp" && piece.orientation == 2 && piece.depth == 0, "ruin piece");
        phases.push_back(piece.box.low.y);
    }
    return phases;
}
} // namespace circuit::test::ruin_sample
