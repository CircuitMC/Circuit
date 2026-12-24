// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "density_pack.hpp"
#include "../../src/server/registries.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/protocol/nbt.hpp>
#include <zlib.h>

namespace circuit::test::jigsaw {
inline constexpr std::uint64_t seed = 543209;
inline const std::vector<std::string> sets{"lab:frame", "lab:beam"};
inline const gameplay::FlatLayers layers{{"minecraft:stone", 128}};
inline constexpr auto plain = "minecraft:plains";
inline constexpr auto template_name = "data/lab/structure/sample.nbt";
inline constexpr auto pool_name = "data/lab/worldgen/template_pool/frame.json";
inline constexpr auto frame = "data/lab/worldgen/structure/frame.json";

// The asymmetric markers reproduce a self-authored calibration pack.
// A rigid ground anchor is one block above the lower corner.
inline void save(const DensityPack& pack, std::string_view filename, const protocol::nbt::Tag& sample) {
    const auto path = pack.root / filename;
    std::filesystem::create_directories(path.parent_path());
    protocol::Writer writer;
    protocol::nbt::write_named(writer, "", sample);
    const auto raw = writer.take();
    auto* stream = gzopen(path.c_str(), "wb");
    require(stream, "open authored jigsaw geometry");
    const auto count = gzwrite(stream, raw.data(), static_cast<unsigned>(raw.size()));
    require(gzclose(stream) == Z_OK && std::cmp_equal(count, raw.size()), "save complete template");
}

inline void write(DensityPack& pack, const contracts::VersionBundle& bundle) {
    using protocol::nbt::Tag;
    using protocol::nbt::TagType;
    const auto coords = [](int x, int y, int z) {
        auto result = Tag::list(TagType::int_);
        for (int component : {x, y, z}) result.push(Tag::int_(component));
        return result;
    };
    auto sample = Tag::compound();
    sample.set("DataVersion", Tag::int_(bundle.data_version));
    sample.set("size", coords(3, 2, 4));
    sample.set("entities", Tag::list(TagType::compound));
    auto palette = Tag::list(TagType::compound);
    for (const auto key : {"minecraft:lime_concrete", "minecraft:gold_block", "minecraft:lapis_block"}) {
        auto state = Tag::compound();
        state.set("Name", Tag::string(key));
        palette.push(std::move(state));
    }
    sample.set("palette", std::move(palette));
    auto cells = Tag::list(TagType::compound);
    int index = 0;
    for (auto pos : {coords(0, 0, 0), coords(2, 0, 0), coords(0, 1, 3)}) {
        auto cell = Tag::compound();
        cell.set("pos", std::move(pos));
        cell.set("state", Tag::int_(index++));
        cells.push(std::move(cell));
    }
    sample.set("blocks", std::move(cells));
    pack.files.clear();
    pack.files["pack.mcmeta"] = R"({"pack":{"pack_format":61,"supported_formats":[61,81],"description":"Frames"}})";
    pack.files[pool_name] = R"({"fallback":"minecraft:empty","elements":[{"weight":1,"element":{
        "element_type":"minecraft:single_pool_element","location":"lab:sample","processors":[],"projection":"rigid"}}]})";
    pack.files["data/lab/tags/worldgen/structure/frames.json"] = R"({"values":["lab:frame"]})";
    for (const auto& key : sets) {
        const auto name = key.substr(4);
        const bool surface = name == "frame";
        pack.files["data/lab/worldgen/structure/" + name + ".json"] =
            R"({"type":"minecraft:jigsaw","biomes":"minecraft:plains","spawn_overrides":{},)"
            R"("step":"surface_structures","terrain_adaptation":"none","start_pool":"lab:frame",)"
            R"("size":1,"use_expansion_hack":false,"max_distance_from_center":32,)" + std::string(surface ?
            R"("start_height":{"absolute":0},"project_start_to_heightmap":"WORLD_SURFACE_WG"})" :
            R"("start_height":{"absolute":25}})");
        pack.files["data/lab/worldgen/structure_set/" + name + ".json"] =
            R"({"structures":[{"structure":")" + key + R"(","weight":1}],"placement":{"type":"minecraft:random_spread",)"
            R"("spacing":4,"separation":1,)" + std::string(surface ?
            R"("salt":10203,"locate_offset":[2,0,3]}})" : R"("salt":10438,"locate_offset":[3,0,3]}})");
    }
    pack.save();
    save(pack, template_name, sample);
}

// Tags of blocks and biomes resolve against the release, as they do in the
// server. Without that catalog every tag would look missing.
inline data::DataPacks load(const contracts::VersionBundle& bundle, const DensityPack& pack) {
    return data::DataPacks::load(bundle, {{}, {pack.root}}, [&](std::string_view registry, std::string_view name)
            -> std::optional<bool> {
        if (registry == "worldgen/biome")
            return name.empty() || server::registry_index(*server::synced_registries(bundle.schema.registries),
                                                          "minecraft:worldgen/biome", name).has_value();
        if (registry != "block") return {};
        return name.empty() || gameplay::registry::find_block(bundle.schema.content_release, name).has_value();
    }).value();
}
} // namespace circuit::test::jigsaw
