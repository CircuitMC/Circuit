// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/structure_program.hpp>
#include "jigsaw_pack.hpp"
#include "../../src/server/density_preset.hpp"
#include "../../src/server/structure_ship.hpp"

namespace circuit::test::ship_sample {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using gameplay::ColumnStructures;

inline Tag coordinates(int x, int y, int z) {
    auto out = Tag::list(TagType::int_);
    for (int value : {x, y, z}) out.push(Tag::int_(value));
    return out;
}

// Authored marker grid, unrelated to any game's template geometry.
// A coloured neighbour reveals the palette draw after each height change.
inline Tag marker(const VersionBundle& bundle, bool orphan = false, bool bad_pair = false) {
    auto root = Tag::compound();
    root.set("DataVersion", Tag::int_(bundle.data_version));
    root.set("size", coordinates(9,6,24));
    auto palettes = Tag::list(TagType::list);
    for (const auto* color : {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray"}) {
        auto palette = Tag::list(TagType::compound);
        const auto material = [&](std::string id) -> Tag& {
            auto item = Tag::compound();
            item.set("Name", Tag::string("minecraft:" + id));
            return palette.push(std::move(item));
        };
        material(std::string(color) + "_concrete");
        auto& chest = material("chest").set("Properties", Tag::compound());
        chest.set("facing", Tag::string("east"));
        chest.set("type", Tag::string("single"));
        chest.set("waterlogged", Tag::string("false"));
        material("structure_block").set("Properties", Tag::compound()).set("mode", Tag::string("data"));
        auto& stair = material("oak_stairs").set("Properties", Tag::compound());
        stair.set("half", Tag::string("bottom"));
        stair.set("shape", Tag::string("straight"));
        stair.set("facing", Tag::string("west"));
        stair.set("waterlogged", Tag::string("false"));
        material("oak_log").set("Properties", Tag::compound()).set("axis", Tag::string("x"));
        auto& fence = material("oak_fence").set("Properties", Tag::compound());
        for (const auto key : {"waterlogged", "north", "south", "east", "west"})
            fence.set(key, Tag::string("false"));
        if (bad_pair && palettes.items().empty()) material("stone");
        palettes.push(std::move(palette));
    }
    root.set("palettes", std::move(palettes));
    auto blocks = Tag::list(TagType::compound);
    const auto cell = [&](int x, int y, int z, int index) -> Tag& {
        auto value = Tag::compound();
        value.set("pos", coordinates(x,y,z));
        value.set("state", Tag::int_(index));
        return blocks.push(std::move(value));
    };
    const auto pair = [&](int z, std::string name) {
        auto& box = cell(4,2,z,1).set("nbt", Tag::compound());
        box.set("id", Tag::string("minecraft:chest"));
        box.set("Items", Tag::list(TagType::end));
        auto& data = cell(4,3,z,2).set("nbt", Tag::compound());
        data.set("id", Tag::string("minecraft:structure_block"));
        data.set("mode", Tag::string("DATA"));
        data.set("metadata", Tag::string(name + "_chest"));
        cell(5,2,z,0);
        cell(3,2,z,3);
        cell(4,2,z+1,4);
        cell(4,2,z-1,5);
    };
    pair(15, "map");
    pair(3, "treasure");
    pair(21, "supply");
    if (orphan) {
        auto& box = cell(0,0,0,1).set("nbt", Tag::compound());
        box.set("id", Tag::string("minecraft:chest"));
        box.set("Items", Tag::list(TagType::end));
    }
    root.set("blocks", std::move(blocks));
    return root;
}

inline void populate(DensityPack& pack, const VersionBundle& bundle, bool beached, int sea, bool stacked = false) {
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":160,
        "from_value":1,"to_value":-1})";
    if (sea != -64) pack.replace(pack.settings, R"("sea_level":-64)", std::string(R"("sea_level":)") + std::to_string(sea));
    pack.replace(pack.settings, R"("size_vertical":2)", R"("size_vertical":1)");
    if (stacked) {
        pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files.at(pack.plains);
        pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})",
            R"({"type":"minecraft:multi_noise","biomes":[
                {"biome":"minecraft:plains","parameters":{"temperature":-0.125,"humidity":0,"continentalness":0,
                    "erosion":0,"depth":0,"weirdness":0,"offset":0}},
                {"biome":"minecraft:desert","parameters":{"temperature":0.125,"humidity":0,"continentalness":0,
                    "erosion":0,"depth":0,"weirdness":0,"offset":0}}]})");
        pack.replace(pack.settings, R"("temperature":0)",
            R"("temperature":{"type":"minecraft:y_clamped_gradient","from_y":44,"to_y":48,"from_value":-0.125,"to_value":0.125})");
    }
    pack.files[jigsaw::frame] = std::string(
        R"({"type":"minecraft:shipwreck","step":"surface_structures","biomes":"minecraft:plains","spawn_overrides":{},"is_beached":)") +
        (beached ? "true}" : "false}");
    pack.files["data/lab/worldgen/structure_set/frame.json"] =
        R"({"structures":[{"structure":"lab:frame","weight":1}],"placement":{"type":"minecraft:random_spread",)"
        R"("spacing":2,"separation":1,"salt":165745295}})";
    pack.save();
    const auto sample = marker(bundle);
    for (const auto* name : {"with_mast", "upsidedown_full", "upsidedown_fronthalf", "upsidedown_backhalf",
             "sideways_full", "sideways_fronthalf", "sideways_backhalf", "rightsideup_full",
             "rightsideup_fronthalf", "rightsideup_backhalf"})
        for (const auto* suffix : {".nbt", "_degraded.nbt"})
            jigsaw::save(pack, std::string("data/minecraft/structure/shipwreck/") + name + suffix, sample);
}

inline auto make(const DensityPack& pack, const VersionBundle& bundle, bool enabled = true) {
    return server::read_spatial_preset(bundle, jigsaw::load(bundle, pack), "lab:hollow", jigsaw::seed,
                                       true, gameplay::ClimateTies::column, enabled);
}

inline std::optional<ColumnStructures> empty(ChunkPos) { return {}; }
// Finishes a pending column that knows only its own structures.
inline auto resume(const gameplay::StructureProgram& program, ChunkPos owner,
                   const gameplay::PendingStructureColumn& stage) {
    return program.resume(owner, stage, [&](ChunkPos pos) -> std::optional<ColumnStructures> {
        if (pos == owner) return stage.structures();
        return {};
    });
}

inline int y(const ColumnStructures& index) {
    const auto* frame = index.start("lab:frame");
    require(frame && frame->pieces.size() == 1, "expected one shipwreck");
    const auto& piece = frame->pieces.front();
    require(piece.id == "minecraft:shipwreck" && piece.orientation == 2 && piece.depth == 0 &&
            piece.box.low.x == 0 && piece.box.low.z == 7 && piece.box.high.x == 8 &&
            piece.box.high.z == 30 && piece.box.high.y - piece.box.low.y == 5, "rotated ship bounds");
    return piece.box.low.y;
}
} // namespace circuit::test::ship_sample
