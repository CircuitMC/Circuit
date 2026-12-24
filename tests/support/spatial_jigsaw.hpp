// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "jigsaw_pack.hpp"

namespace circuit::test::jigsaw {
// Two authored two-cell markers, with the same set salt. The observed
// calibration pack calls its two biomes a and b. Use distinct registered
// names here so the fixtures can share the network biome registry.
inline void spatial(DensityPack& pack, const contracts::VersionBundle& bundle, bool stacked = false, bool ridge = false) {
    using protocol::nbt::Tag;
    using protocol::nbt::TagType;
    auto noise = std::move(pack.files);
    write(pack, bundle);
    pack.files.merge(noise);
    pack.files["data/minecraft/worldgen/biome/desert.json"] = pack.files.at(pack.plains);
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":160,
        "from_value":1,"to_value":-1})";
    pack.replace(pack.preset, R"({"type":"minecraft:fixed","biome":"minecraft:plains"})", stacked ?
        R"({"type":"minecraft:multi_noise","biomes":[
             {"biome":"minecraft:plains","parameters":{"temperature":-0.125,"humidity":0,"continentalness":0,
                "erosion":0,"depth":0,"weirdness":0,"offset":0}},
             {"biome":"minecraft:desert","parameters":{"temperature":0.125,"humidity":0,"continentalness":0,
                "erosion":0,"depth":0,"weirdness":0,"offset":0}}]})" :
        R"({"type":"minecraft:checkerboard","scale":0,"biomes":["minecraft:plains","minecraft:desert"]})");
    if (stacked)
        pack.replace(pack.settings, R"("temperature":0)",
            R"("temperature":{"type":"minecraft:y_clamped_gradient","from_y":40,"to_y":54,"from_value":-1,"to_value":1})");
    constexpr auto beam = "data/lab/worldgen/structure/beam.json";
    pack.files[beam] = pack.files.at(frame);
    pack.replace(beam, "minecraft:plains", "minecraft:desert");
    pack.replace("data/lab/worldgen/structure_set/beam.json", "10438", "10203");
    if (ridge) pack.spatial();
    pack.save();

    const auto diagonal = [](int n) {
        auto result = Tag::list(TagType::int_);
        for (int k = 0; k < 3; ++k) result.push(Tag::int_(n));
        return result;
    };
    auto piece = Tag::compound();
    piece.set("DataVersion", Tag::int_(bundle.data_version));
    if (ridge) {
        auto size = Tag::list(TagType::int_);
        for (int n : {6, 2, 6}) size.push(Tag::int_(n));
        piece.set("size", std::move(size));
    } else piece.set("size", diagonal(2));
    piece.set("entities", Tag::list(TagType::compound));
    auto palette = Tag::list(TagType::compound);
    auto cells = Tag::list(TagType::compound);
    for (int n : {0, 1}) {
        auto material = Tag::compound();
        material.set("Name", Tag::string(n ? "minecraft:gold_block" : "minecraft:lime_concrete"));
        palette.push(std::move(material));
        auto cell = Tag::compound();
        cell.set("state", Tag::int_(n));
        if (n && ridge) {
            auto corner = Tag::list(TagType::int_);
            for (int value : {5, 1, 5}) corner.push(Tag::int_(value));
            cell.set("pos", std::move(corner));
        } else cell.set("pos", diagonal(n));
        cells.push(std::move(cell));
    }
    piece.set("palette", std::move(palette));
    piece.set("blocks", std::move(cells));
    save(pack, template_name, piece);
}
} // namespace circuit::test::jigsaw
