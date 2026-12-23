// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/trial_layout.hpp"
#include "../../src/server/structure_resource.hpp"
#include <circuit/gameplay/item_ids.hpp>

namespace circuit::test {
namespace {
void estate(DensityPack& pack,const VersionBundle& bundle,const data::DataPacks* archive) {
    trial_sample::configure(pack,false,9);
    pack.replace(pack.settings,R"("sea_level":-64)",R"("sea_level":63)");
    pack.replace(pack.shape,R"("to_y":160)",R"("to_y":256)");
    pack.files[jigsaw::frame]=R"({"type":"minecraft:woodland_mansion","step":"surface_structures",
        "biomes":["minecraft:plains","minecraft:desert"],"spawn_overrides":{}})";
    pack.save();
    using namespace trial_sample;
    const auto write=[&](std::string name,BlockPos size) {
        auto path="data/minecraft/structure/woodland_mansion/"+name+".nbt";
        if (archive) {
            namespace format=server::template_nbt;
            const auto model=format::load(bundle,*archive,"minecraft:woodland_mansion/"+name,format::read_root);
            require(model.has_value(),model ? "" : model.error());
            jigsaw::save(pack,path,*model);
            return;
        }
        Pattern model;
        model.add({0,0,0},"birch_planks",{});
        const auto marker=[&](BlockPos p,const char* label) {
            auto box=Tag::compound();
            box.set("id",Tag::string("minecraft:structure_block"));
            box.set("metadata",Tag::string(label));
            box.set("mode",Tag::string("DATA"));
            model.add(p,"structure_block",{{"mode","data"}},std::move(box));
        };
        if (name=="1x1_a4") marker({6,6,3},"ChestWest");
        if (name=="2x2_a1") {
            marker({12,1,3},"Warrior");
            marker({2,2,8},"Group of Allays");
        }
        if (name=="2x2_b2") marker({2,1,7},"Mage");
        auto root=Tag::compound();
        root.set("DataVersion",Tag::int_(bundle.data_version));
        root.set("size",coordinates(size.x,size.y,size.z));
        root.set("entities",Tag::list(TagType::end));
        root.set("palette",model.states);
        root.set("blocks",model.cells);
        jigsaw::save(pack,path,root);
    };
    write("entrance",{21,19,16});
    write("1x2_c_stairs",{7,22,15});
    write("1x2_d_stairs",{7,22,15});
    for (auto name : {"corridor_floor","carpet_north","carpet_east","carpet_south_1","carpet_south_2",
                "carpet_west_1","carpet_west_2","indoors_door_1","indoors_door_2","indoors_wall_1","indoors_wall_2",
                "roof","roof_corner","roof_inner_corner","roof_front","small_wall","small_wall_corner","wall_corner",
                "wall_flat","wall_window"}) write(name,{1,1,1});
    for (auto [type,variants] : {std::pair{"1x1_a",5},{"1x1_as",4},{"1x1_b",5},
                {"1x2_a",9},{"1x2_b",5},{"1x2_c",4},{"1x2_d",5},{"1x2_s",2},{"1x2_se",1},
                {"2x2_a",4},{"2x2_b",5},{"2x2_s",1}}) {
        const int x=type[0]=='2' ? 15 : 7,z=type[2]=='2' ? 15 : 7;
        for (int i=1;i<=variants;++i) write(type+std::to_string(i),{x,8,z});
    }
}

void inspect_estate(const VersionBundle& bundle,const data::DataPacks* archive) {
    DensityPack pack;
    estate(pack,bundle,archive);
    const auto terrain=ship_sample::make(pack,bundle);
    require(terrain.has_value(),terrain ? "" : terrain.error());
    const auto& world=*terrain;
    const auto program=world->structures();
    const auto west=program->column({3,-2},ship_sample::empty).value();
    const auto resumed=program->resume({},west.origins.at({}),ship_sample::empty).value();
    const auto& rooms=resumed.index.start("lab:frame")->pieces;
    require(rooms.size()==484 && rooms[0].box.low==BlockPos{-4,95,-8} && rooms[0].id=="minecraft:wmp" &&
            rooms[390].box.low==BlockPos{41,103,17} && rooms[390].box.high==BlockPos{55,124,23},
            "stair landing fits both storeys");
    protocol::Reader reader(resumed.index.bytes());
    const auto compound=protocol::nbt::read_network(reader).value();
    const auto& pieces=compound.find("starts")->find("lab:frame")->find("Children")->items();
    require(pieces[390].find("Template")->text()=="1x2_d_stairs" &&
            pieces[396].find("Template")->text()==(bundle.protocol==769 ? "1x1_b2" : "1x1_b3") &&
            pieces[466].find("Mi")->text()=="FRONT_BACK","version-dependent room and mirror");
    const auto boxes=world->initial_blocks({},world->column({}));
    require(boxes.at({15,101,12}).loot.key=="minecraft:chests/woodland_mansion" &&
            boxes.at({15,101,12}).loot.seed==3853998875738340808LL,"west-facing mansion reward");
    const auto party=world->initial_entities({1,-2});
    require(std::ranges::any_of(party,[](const auto& e){
        return e.kind==EntityKind::vindicator && e.mob().persistent &&
               e.mob().equipped().profile.gear[0].item==gameplay::items::iron_axe &&
               block_of(e.position)==BlockPos{29,96,-28};
    }),"persistent armed guard");
    const auto count=std::ranges::count_if(party,[](const auto& e){
        return e.kind==EntityKind::allay && e.mob().persistent && block_of(e.position)==BlockPos{19,97,-23};
    });
    require(count>=1 && count<=3,"one cage group");
    const auto top=world->initial_entities({1,0});
    require(std::ranges::any_of(top,[](const auto& e){
        return e.kind==EntityKind::evoker && e.mob().persistent && block_of(e.position)==BlockPos{19,115,0};
    }),"mirrored mage anchor");
    require(program->column({},ship_sample::empty).value().index==resumed.index,"order-independent mansion graph");
}
CIRCUIT_TEST("mansion floor plan survives reverse requests with independent treasure and inhabitants") {
    for (auto version : {"java-1.21.4","java-1.21.8"})
        inspect_estate(**BundleRegistry::select_for_replay(version,portal_rules),nullptr);
}
CIRCUIT_TEST("official woodland mansion rooms include mirrored fixtures and secret rooms") {
    for (auto version : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle=**BundleRegistry::select_for_replay(version,portal_rules);
        const auto* jar=official_jar(bundle.protocol==769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto lookup=[](std::string_view,std::string_view)->std::optional<bool> { return true; };
        const auto data=data::DataPacks::load(bundle,{jar,{}},lookup).value();
        inspect_estate(bundle,&data);
    }
}
} // namespace
} // namespace circuit::test
