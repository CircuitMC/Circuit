// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "jigsaw_pack.hpp"

namespace circuit::test::jigsaw {
// The three authored pieces have different vertical socket levels. The
// two pairs of duplicate layouts allow observing the pool choice by id.
inline void linked(DensityPack& pack, const contracts::VersionBundle& bundle,
                   std::string gate = "lab:mate", std::string joint = "aligned") {
    write(pack, bundle);
    using protocol::nbt::Tag;
    using protocol::nbt::TagType;
    using contracts::BlockPos;
    const auto position = [](BlockPos pos) {
        auto list = Tag::list(TagType::int_);
        for (const int n : {pos.x, pos.y, pos.z}) list.push(Tag::int_(n));
        return list;
    };
    const auto shape = [&](BlockPos extent, auto populate) {
        auto geometry = Tag::compound();
        geometry.set("DataVersion", Tag::int_(bundle.data_version));
        geometry.set("size", position(extent));
        geometry.set("entities", Tag::list(TagType::compound));
        auto blocks = Tag::list(TagType::compound);
        auto palette = Tag::list(TagType::compound);
        const auto block = [&](BlockPos offset, const std::string& name,
                               std::string orientation = {}, Tag config = {}) {
            auto cell = Tag::compound();
            cell.set("pos", position(offset));
            cell.set("state", Tag::int_(static_cast<int>(palette.items().size())));
            auto state = Tag::compound();
            state.set("Name", Tag::string("minecraft:" + name));
            if (!orientation.empty()) {
                state.set("Properties", Tag::compound()).set("orientation", Tag::string(orientation));
                cell.set("nbt", std::move(config));
            }
            palette.push(std::move(state));
            blocks.push(std::move(cell));
        };
        const auto socket = [&](BlockPos offset, std::string side, std::string pool,
                                std::string name, std::string target, std::string final) {
            auto data = Tag::compound();
            data.set("id", Tag::string("minecraft:jigsaw"));
            data.set("joint", Tag::string(joint));
            data.set("name", Tag::string(name));
            data.set("target", Tag::string(target));
            data.set("pool", Tag::string(pool));
            data.set("selection_priority", Tag::int_(0));
            data.set("placement_priority", Tag::int_(0));
            data.set("final_state", Tag::string("minecraft:" + final));
            block(offset, "jigsaw", side + "_up", std::move(data));
        };
        populate(block, socket);
        geometry.set("palette", std::move(palette));
        geometry.set("blocks", std::move(blocks));
        return geometry;
    };
    const auto root = shape({3,2,4}, [&](auto block, auto socket) {
        block({0,0,0}, "lime_concrete");
        block({2,0,0}, "gold_block");
        block({0,1,3}, "lapis_block");
        socket({2,0,1}, "east", "lab:tail", "lab:gate", gate, "redstone_block");
    });
    const auto tail = shape({4,3,3}, [](auto block, auto socket) {
        block({3,2,0}, "gold_block");
        socket({0,1,1}, "west", "minecraft:empty", "lab:mate", "minecraft:empty", "iron_block");
        socket({3,1,2}, "east", "lab:cap", "lab:egress", "lab:bridge", "diamond_block");
    });
    const auto cap = shape({2,5,3}, [](auto block, auto socket) {
        block({1,4,0}, "gold_block");
        socket({0,0,0}, "west", "minecraft:empty", "lab:bridge", "minecraft:empty", "iron_block");
    });
    save(pack, template_name, root);
    for (const auto& key : {std::string("tail"), std::string("cap")}) {
        const auto& part = key == "tail" ? tail : cap;
        save(pack, "data/lab/structure/" + key + ".nbt", part);
        save(pack, "data/lab/structure/" + key + "_alt.nbt", part);
        pack.files["data/lab/worldgen/template_pool/" + key + ".json"] =
            R"({"fallback":"minecraft:empty","elements":[{"weight":1,"element":{)"
            R"("element_type":"minecraft:single_pool_element","location":"lab:)" + key +
            R"(","processors":[],"projection":"rigid"}},{"weight":2,"element":{)"
            R"("element_type":"minecraft:single_pool_element","location":"lab:)" + key +
            R"(_alt","processors":[],"projection":"rigid"}}]})";
    }
    for (const auto key : {frame, "data/lab/worldgen/structure/beam.json"})
        pack.replace(key, R"("size":1)", R"("size":2)");
    pack.save();
}
} // namespace circuit::test::jigsaw
