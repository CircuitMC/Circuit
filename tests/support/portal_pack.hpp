// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "ship_pack.hpp"

namespace circuit::test::portal_sample {
using namespace contracts;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

inline constexpr std::string_view table = "minecraft:chests/ruined_portal";
inline constexpr std::string_view single = "data/minecraft/structure/ruined_portal/portal_2.nbt";

inline std::string setup(std::string_view placement, std::string odds = "0.5", std::string weight = "1") {
    return std::string(R"({"placement":")") + std::string(placement) + R"(","air_pocket_probability":)" + odds +
        R"(,"mossiness":0.2,"can_be_cold":true,"overgrown":false,"vines":false,)"
        R"("replace_with_blackstone":false,"weight":)" + weight + "}";
}

// A single chest in a self-authored volume isolates its stream and
// footprint. A second probe places two rows of metal markers across it.
inline Tag probe(const VersionBundle& bundle, BlockPos size, bool strip = false, std::string loot = std::string(table)) {
    using ship_sample::coordinates;
    auto tag = Tag::compound();
    tag.set("DataVersion",Tag::int_(bundle.data_version));
    tag.set("size",coordinates(size.x,size.y,size.z));
    tag.set("entities",Tag::list(TagType::end));
    auto palette = Tag::list(TagType::compound);
    auto add = [&](std::string id) -> Tag& {
        auto value = Tag::compound();
        value.set("Name",Tag::string("minecraft:" + id));
        return palette.push(std::move(value));
    };
    auto& box = add("chest").set("Properties",Tag::compound());
    box.set("facing",Tag::string("east"));
    box.set("type",Tag::string("single"));
    box.set("waterlogged",Tag::string("false"));
    auto cells = Tag::list(TagType::compound);
    const auto cell = [&](int x, int y, int z, int n) -> Tag& {
        auto value = Tag::compound();
        value.set("pos",coordinates(x,y,z));
        value.set("state",Tag::int_(n));
        return cells.push(std::move(value));
    };
    auto& data = (strip ? cell(0,2,1,0) : cell(2,2,2,0)).set("nbt",Tag::compound());
    data.set("id",Tag::string("minecraft:chest"));
    data.set("LootTable",Tag::string(std::move(loot)));
    if (strip) {
        add("obsidian");
        add("gold_block");
        for (int x = 4; x < 14; ++x) {
            cell(x,3,1,1);
            cell(x,3,0,2);
        }
    }
    tag.set("blocks",std::move(cells));
    tag.set("palette",std::move(palette));
    return tag;
}

inline void write(DensityPack& pack, const VersionBundle& bundle, std::string rows,
                  BlockPos size, bool dense = false, bool water = false, bool strip = false) {
    pack.files[pack.shape] = R"({"type":"minecraft:y_clamped_gradient","from_y":-64,"to_y":160,
        "from_value":1,"to_value":-1})";
    if (water) pack.replace(pack.settings, R"("sea_level":-64)", R"("sea_level":60)");
    pack.replace(pack.settings,R"("size_vertical":2)",R"("size_vertical":1)");
    pack.files[jigsaw::frame] =
        R"({"type":"minecraft:ruined_portal","step":"surface_structures","biomes":"minecraft:plains",)"
        R"("spawn_overrides":{},"setups":[)" + rows + "]}";
    pack.files["data/lab/worldgen/structure_set/frame.json"] = std::string(
        R"({"structures":[{"structure":"lab:frame","weight":1}],"placement":{"type":"minecraft:random_spread",)") +
        (dense ? R"("spacing":3,"separation":1,)" : R"("spacing":5,"separation":4,)") + R"("salt":14357621}})";
    pack.save();
    for (int n = 0; n < 13; ++n) {
        const auto path = std::string("data/minecraft/structure/ruined_portal/") +
            (n < 10 ? "portal_" : "giant_portal_") + std::to_string(n % 10 + 1) + ".nbt";
        jigsaw::save(pack,path,probe(bundle,size,strip));
    }
}

inline Tag piece(const gameplay::ColumnStructures& index) {
    protocol::Reader in(index.bytes());
    const auto root = protocol::nbt::read_network(in);
    const auto* starts = root ? root->find("starts") : nullptr;
    const auto* frame = starts ? starts->find("lab:frame") : nullptr;
    const auto* children = frame ? frame->find("Children") : nullptr;
    require(children && children->items().size() == 1 && !in.remaining(),"one portal piece in the original column");
    return children->items().front();
}
} // namespace circuit::test::portal_sample
