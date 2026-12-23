// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/trial_layout.hpp"
#include "../../src/server/structure_resource.hpp"
#include <circuit/gameplay/item_ids.hpp>

namespace circuit::test {
namespace {
struct CityModel { const char* name; BlockPos size; };
constexpr CityModel rooms[]{
    {"base_floor",{10,4,10}},{"base_roof",{12,2,12}},{"bridge_end",{5,6,2}},
    {"bridge_gentle_stairs",{5,7,8}},{"bridge_piece",{5,6,4}},{"bridge_steep_stairs",{5,7,4}},
    {"fat_tower_base",{13,4,13}},{"fat_tower_middle",{13,8,13}},{"fat_tower_top",{17,6,17}},
    {"second_floor_1",{12,8,12}},{"second_floor_2",{12,8,12}},{"second_roof",{14,2,14}},{"ship",{13,24,29}},
    {"third_floor_1",{14,8,14}},{"third_floor_2",{14,8,14}},{"third_roof",{16,2,16}},
    {"tower_base",{7,7,7}},{"tower_floor",{7,4,7}},{"tower_piece",{7,4,7}},{"tower_top",{9,5,9}}
};
void city_pack(DensityPack& pack,const VersionBundle& bundle,const data::DataPacks* archive) {
    trial_sample::configure(pack,false,7);
    pack.replace(pack.settings,R"("sea_level":-64)",R"("sea_level":63)");
    pack.replace(pack.shape,R"("to_y":160)",R"("to_y":256)");
    pack.files[jigsaw::frame]=R"({"type":"minecraft:end_city","step":"surface_structures",
        "biomes":["minecraft:plains","minecraft:desert"],"spawn_overrides":{}})";
    pack.save();
    using namespace trial_sample;
    for (const auto& [name,size] : rooms) {
        const auto path=std::string("data/minecraft/structure/end_city/")+name+".nbt";
        if (archive) {
            namespace format=server::template_nbt;
            auto data=format::load(bundle,*archive,std::string("minecraft:end_city/")+name,format::read_root);
            require(data.has_value(),data ? "" : data.error());
            jigsaw::save(pack,path,*data);
            continue;
        }
        // Only the envelope and two anchor types matter in the sparse fixture.
        Pattern model;
        model.add({0,0,0},"purpur_block",{});
        const auto mark=[&](BlockPos site,const char* value) {
            auto data=Tag::compound();
            data.set("id",Tag::string("minecraft:structure_block"));
            data.set("mode",Tag::string("DATA"));
            data.set("metadata",Tag::string(value));
            model.add(site,"structure_block",{{"mode","data"}},std::move(data));
        };
        if (std::string_view(name)=="base_floor") mark({3,2,9},"Sentry");
        if (std::string_view(name)=="ship") mark({6,5,7},"Elytra");
        auto root=Tag::compound();
        root.set("DataVersion",Tag::int_(bundle.data_version));
        root.set("size",coordinates(size.x,size.y,size.z));
        root.set("entities",Tag::list(TagType::end));
        root.set("palette",model.states);
        root.set("blocks",model.cells);
        jigsaw::save(pack,path,root);
    }
}
void verify_city(const VersionBundle& bundle,const data::DataPacks* archive) {
    DensityPack pack;
    city_pack(pack,bundle,archive);
    const auto terrain=ship_sample::make(pack,bundle);
    require(terrain.has_value(),terrain ? "" : terrain.error());
    const auto& world=*terrain;
    const auto program=world->structures();
    constexpr ChunkPos bow{-6,0};
    const auto distant=program->column(bow,ship_sample::empty).value();
    const auto origin=program->resume({},distant.origins.at({}),ship_sample::empty).value();
    const auto& parts=origin.index.start("lab:frame")->pieces;
    require(parts.size()==105 && parts[0].box.low==BlockPos{-2,95,-2} && parts[0].orientation==2 &&
            parts[4].depth==677283168 && parts[14].box.low==BlockPos{-90,126,-4} &&
            parts[14].box.high==BlockPos{-62,149,8},"branch and detached ship");
    const auto negative=program->initial({-7,0}).value();
    const auto& west=negative.structures().start("lab:frame")->pieces;
    require(west.size()==18 && west[4].depth==-1825218781,"negative city branch id");
    const auto display=world->initial_entities(bow);
    require(std::ranges::count_if(display,[](const auto& e) {
        if (e.kind!=EntityKind::item_frame) return false;
        const auto& frame=e.wall().object;
        return frame.item.item==gameplay::items::elytra && frame.face==Direction::east &&
               frame.cell==BlockPos{-83,131,2} && e.position==frame.center(false);
    })==1,"one rotated elytra");
    const auto ground=world->initial_entities({0,-1});
    require(std::ranges::any_of(ground,[](const auto& e) {
        return e.kind==EntityKind::shulker && block_of(e.position)==BlockPos{4,97,-2} && e.mob().health==30.f;
    }),"ground sentry");
    require(origin.index==program->column({},ship_sample::empty).value().index,"same city from either direction");
    if (!archive) return;
    const auto chests=world->initial_blocks(bow,world->column(bow));
    require(chests.at({-83,130,1}).loot.seed==-2813117166522188323LL &&
            chests.at({-83,130,3}).loot.seed==-4227598743948096289LL &&
            chests.at({-83,130,1}).loot.key=="minecraft:chests/end_city_treasure","ordered ship rewards");
    const auto galley=world->initial_blocks({-5,0},world->column({-5,0}));
    const auto& stand=galley.at({-65,133,2});
    require(stand.kind==BlockType::brewing_stand && stand.slots.size()==5 &&
            stand.slots.front().item==gameplay::items::potion && stand.slots[2]==stand.slots[0] &&
            !stand.slots[1].count,"two bottles on the ship");
}

CIRCUIT_TEST("end city branches recover signed ids and ship residents across column order") {
    for (auto release : {"java-1.21.4","java-1.21.8"})
        verify_city(**BundleRegistry::select_for_replay(release,portal_rules),nullptr);
}
CIRCUIT_TEST("selected built-in end city templates keep ship and tower furniture") {
    for (auto release : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle=**BundleRegistry::select_for_replay(release,portal_rules);
        const auto* jar=official_jar(bundle.protocol==769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto lookup=[](std::string_view,std::string_view)->std::optional<bool> { return true; };
        auto packs=data::DataPacks::load(bundle,{jar,{}},lookup).value();
        verify_city(bundle,&packs);
    }
}
} // namespace
} // namespace circuit::test
