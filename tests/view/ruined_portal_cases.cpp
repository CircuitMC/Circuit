// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/portal_pack.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::test {
namespace {
namespace rupo = portal_sample;
using rupo::setup;

CIRCUIT_TEST("ruined portal choices preserve the exact location, configuration and mirror before any painting") {
    for (const auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        const auto options = setup("underground","1") + "," + setup("in_mountain","1") + "," +
            setup("on_land_surface") + "," + setup("in_nether");
        DensityPack pack;
        rupo::write(pack,bundle,options,{7,6,9},true);
        const auto pass = ship_sample::make(pack,bundle).value()->structures();
        for (const auto& [pos,name,y,n] : std::initializer_list<std::tuple<ChunkPos,const char*,int,int>>{
                {{0,1},"underground",35,4}, {{-3,0},"in_mountain",41,2},
                {{1,3},"in_nether",47,1}, {{4,0},"on_land_surface",47,7}}) {
            const auto start = pass->initial(pos).value();
            const auto piece = rupo::piece(start.structures());
            require(piece.find("id")->text() == "minecraft:rupo" && piece.find("O")->integer() == 2 &&
                    piece.find("VerticalPlacement")->text() == name && piece.find("TPY")->integer() == y &&
                    piece.find("Template")->text() == "minecraft:ruined_portal/portal_" + std::to_string(n),
                    "four equal choices use one shared draw before template selection");
            if (pos == ChunkPos{0,1}) {
                const auto& box = start.structures().start("lab:frame")->pieces.front().box;
                require(piece.find("Mirror")->text() == "FRONT_BACK" &&
                        piece.find("Rotation")->text() == "CLOCKWISE_90" &&
                        piece.find("Properties")->find("air_pocket")->integer() == 1 &&
                        box.low == BlockPos{-1,35,11} && box.high == BlockPos{7,40,17},
                        "reflection about the local origin precedes rotation about the centre");
            }
        }
        DensityPack sand;
        rupo::write(sand,bundle,setup("partly_buried","0"),{7,6,9},true);
        const auto source = ship_sample::make(sand,bundle).value();
        const auto piece = rupo::piece(source->structures()->initial({0,1}).value().structures());
        require(piece.find("TPY")->integer() == 43 && piece.find("Template")->text().ends_with("portal_6"),
                "zero pocket probability and a single setup do not consume random numbers");
    }
}

CIRCUIT_TEST("ruined portal chests across columns follow the centre decoration stream and retain water") {
    for (const auto id : {"java-1.21.4","java-1.21.8"}) for (bool submerged : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        const auto owner = submerged ? ChunkPos{-3,0} : ChunkPos{-2,-2};
        const auto loc = submerged ? BlockPos{-43,49,10} : BlockPos{-27,61,-22};
        const auto seed = submerged ? -4800250164519041004LL : 3174070549496860875LL;
        DensityPack pack;
        rupo::write(pack,bundle,submerged ? setup("on_ocean_floor","0") : setup("on_land_surface"),
                    {14,7,6},true,true,true);
        const auto field = Terrain::cache_columns(ship_sample::make(pack,bundle).value());
        const auto pass = field->structures();
        const auto neighbor = ChunkPos{owner.x,owner.z+1};
        const auto first = pass->column(neighbor,ship_sample::empty).value();
        const auto& origin = first.origins.at(owner);
        const auto record = rupo::piece(origin.structures());
        require(record.find("Mirror")->text()=="FRONT_BACK" &&
                record.find("Rotation")->text()=="COUNTERCLOCKWISE_90" &&
                record.find("TPY")->integer()==loc.y-2, "one immutable portal start");
        const auto after = pass->resume(owner,origin,ship_sample::empty).value();
        require(after.index == pass->column(owner,ship_sample::empty).value().index &&
                after.adjustments.empty(), "the final height is independent of activation order");
        const auto cells = field->column(owner);
        const auto objects = field->initial_blocks(owner,cells);
        const auto& chest = objects.at(loc);
        const auto slot = (loc.y - field->shape().min_y)*256 + (loc.z&15)*16 + (loc.x&15);
        const auto state = field->palette()[cells.at(slot)];
        require(chest.valid_loot() && chest.loot.id()==rupo::table && chest.loot.seed==seed &&
                state.type()==BlockType::chest && state.flag()==submerged,
                "one unopened local chest carries the foreign stream seed");
    }
}

CIRCUIT_TEST("ruined portals reject ambiguous placements and unrecognized block entity payloads") {
    for (const auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        for (const auto& rows : {std::string{},setup("below"),setup("in_nether","-0.25"),
                                 setup("on_land_surface","1.5"),setup("in_mountain","1","0")}) {
            DensityPack invalid;
            rupo::write(invalid,bundle,rows,{7,7,7});
            require(!ship_sample::make(invalid,bundle),"invalid portal configuration");
        }
        DensityPack pack;
        rupo::write(pack,bundle,setup("on_land_surface"),{7,7,7});
        jigsaw::save(pack,rupo::single,rupo::probe(bundle,{7,7,7},false,"lab:unknown"));
        require(!ship_sample::make(pack,bundle),"no substitution of an unknown chest table");
        jigsaw::save(pack,rupo::single,rupo::probe(bundle,{17,7,7}));
        require(!ship_sample::make(pack,bundle),"reflection remains within the placement window");
    }
}
} // namespace
} // namespace circuit::test
