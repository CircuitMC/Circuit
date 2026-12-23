// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/trial_layout.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>

namespace circuit::test {
namespace {
using ship_sample::empty;
using Category = BiomePopulation::Category;

void keep(DensityPack& pack) {
    trial_sample::configure(pack,false,30);
    pack.files[jigsaw::frame] = R"({"type":"minecraft:fortress","step":"underground_decoration",
        "biomes":["minecraft:plains","minecraft:desert"],"spawn_overrides":{"monster":{
        "bounding_box":"piece","spawns":[
            {"type":"minecraft:blaze","weight":10,"minCount":2,"maxCount":3},
            {"type":"minecraft:zombified_piglin","weight":5,"minCount":4,"maxCount":4},
            {"type":"minecraft:wither_skeleton","weight":8,"minCount":5,"maxCount":5},
            {"type":"minecraft:skeleton","weight":2,"minCount":5,"maxCount":5},
            {"type":"minecraft:magma_cube","weight":3,"minCount":4,"maxCount":4}]}}})";
    pack.save();
}

bool marker(const ColumnStructures& index, std::size_t part, std::string_view key) {
    protocol::Reader reader(index.bytes());
    const auto data = protocol::nbt::read_network(reader).value();
    const auto& children = data.find("starts")->find("lab:frame")->find("Children")->items();
    return children.at(part).find(key)->integer() == 1;
}

CIRCUIT_TEST("ocean monument topology, sponge seams and elder owners follow the start seed") {
    for (auto release : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle=**BundleRegistry::select_for_replay(release,portal_rules);
        DensityPack pack;
        trial_sample::configure(pack,false,7);
        pack.replace(pack.settings,R"("sea_level":-64)",R"("sea_level":63)");
        pack.replace(pack.shape,R"("to_y":160)",R"("to_y":128)");
        const char* tag="data/minecraft/tags/worldgen/biome/required_ocean_monument_surrounding.json";
        pack.files[tag]=R"({"values":["minecraft:plains","minecraft:desert"]})";
        pack.files[jigsaw::frame]=R"({"type":"minecraft:ocean_monument","step":"surface_structures",
            "biomes":["minecraft:plains","minecraft:desert"],"spawn_overrides":{
            "monster":{"bounding_box":"full","spawns":[{"type":"minecraft:guardian","weight":1,"minCount":2,"maxCount":4}]},
            "axolotls":{"bounding_box":"full","spawns":[]},"underground_water_creature":{"bounding_box":"full","spawns":[]}}})";
        pack.save();
        const auto field=ship_sample::make(pack,bundle).value();
        const auto source=field->structures();
        auto upper=field->column({-1,-1});
        const auto outside=source->column({-1,-1},empty).value();
        const auto start=ship_sample::resume(*source, {}, outside.origins.at({})).value();
        const auto& part=start.index.start("lab:frame")->pieces.front();
        require(part.id=="minecraft:omb" && part.orientation==0 && part.box.low==BlockPos{-29,39,-29} &&
                part.box.high==BlockPos{28,61,28},"single monument envelope");
        const auto lookup=[&](ChunkPos owner)->const ColumnStructures* {
            return owner==ChunkPos{} ? &start.index : nullptr;
        };
        auto pool=[&](Category c,int y=50) {
            return source->saved_population(outside.index,{-10,y,-4},c,lookup);
        };
        const auto* guardians=pool(Category::monster);
        require(guardians && guardians->total==1 && guardians->permits(EntityKind::guardian) &&
                guardians->groups.front().minimum==2 && guardians->groups.front().maximum==4 &&
                pool(Category::axolotls) && !pool(Category::axolotls)->total && pool(Category::underground) &&
                !pool(Category::creature) && !pool(Category::monster,62),"full water spawn override");
        for (auto p : {BlockPos{-17,45,-15},BlockPos{-1,53,-1},BlockPos{16,42,-12}}) {
            const auto residents=field->initial_entities(chunk_of(p));
            require(residents.size()==1 && residents.front().kind==EntityKind::elder_guardian &&
                    residents.front().mob().health==80.f && residents.front().mob().persistent &&
                    block_of(residents.front().position)==p,"one elder per chamber");
        }
        const auto name=[&](BlockPos p) {
            const auto column=field->column(chunk_of(p));
            const auto slot=column.at((p.y+64)*256+(p.z&15)*16+(p.x&15));
            const auto raw=physics::registry_state_of(field->palette()[slot]).value();
            return registry::game_name(registry::block_of(raw).value());
        };
        for (int x : {11,12}) for (int y : {43,44}) for (int z : {16,17})
            require(name({x,y,z})=="gold_block","treasure frame");
        require(name({-11,49,6})=="wet_sponge" && name({-11,50,6})=="wet_sponge" &&
                name({-11,50,2})!="wet_sponge" && upper==field->column({-1,-1}),"stable upper sponge room");
        pack.files[tag]=R"({"replace":true,"values":["minecraft:plains"]})";
        pack.save();
        const auto veto=ship_sample::make(pack,bundle).value();
        // A column where nothing starts has no first stage to save.
        const auto vetoed=veto->structures()->initial({});
        require(!vetoed && vetoed.error()=="expected a structure origin" &&
                veto->structures()->column({-1,-1},empty).value().origins.empty(),"disallowed coast vetoes start");
    }
}

CIRCUIT_TEST("temple markers settle to the surveyed floor and own each underground reward once") {
    for (auto version : {"java-1.21.4","java-1.21.8"}) for (bool jungle : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version,portal_rules);
        DensityPack pack;
        trial_sample::configure(pack,false,3);
        pack.replace(pack.settings,R"("sea_level":-64)",R"("sea_level":63)");
        pack.replace(pack.shape,R"("to_y":160)",R"("to_y":256)");
        pack.files[jigsaw::frame]=R"({"type":"minecraft:desert_pyramid","step":"surface_structures",
            "biomes":["minecraft:plains","minecraft:desert"],"spawn_overrides":{}})";
        if (jungle) pack.replace(jigsaw::frame,"desert_pyramid","jungle_temple");
        pack.save();
        const auto field=ship_sample::make(pack,bundle).value();
        const auto source=field->structures();
        const auto origin=source->initial({}).value();
        const auto* record=origin.structures().start("lab:frame");
        require(record && record->pieces.front().box.low.y==64 &&
                record->pieces.front().id==(jungle ? "minecraft:tejp" : "minecraft:tedp"),"unsettled start");
        const auto prior=field->column({1,0});
        const auto active=ship_sample::resume(*source, {}, origin).value();
        const auto& piece=active.index.start("lab:frame")->pieces.front();
        require(piece.orientation==0 && piece.box.low.y==(jungle ? 96 : 94) &&
                marker(active.index,0,jungle ? "placedTrap2" : "hasPlacedChest3"),"settled start");
        const auto cells=field->column({});
        const auto objects=field->initial_blocks({},cells);
        const auto chest=[&](BlockPos p,std::int64_t seed,bool trap=false) {
            const auto& box=objects.at(p);
            require(box.kind==(trap ? BlockType::dispenser : BlockType::chest) && box.valid_loot() &&
                    box.loot.seed==seed && box.slots.size()==(trap ? 9u : 27u),"observed private loot stream");
        };
        if (jungle) {
            chest({3,94,1},-4558783022752770770LL,true);
            chest({9,94,3},-7214256495341572734LL,true);
            chest({8,93,3},9121568793261547365LL);
            chest({9,93,10},-35615508747119928LL);
            const auto block=[&](int x,int y,int z) {
                return field->palette()[cells.at((y+64)*256+z*16+x)];
            };
            require(block(9,94,8)==blocks::piston(Direction::up,true) &&
                    block(5,93,6).is(BlockType::redstone_wire) && block(8,94,12).is(BlockType::lever),
                    "wiring, puzzle and piston are active states");
        } else {
            chest({10,83,8},-2223795493016841617LL);
            chest({12,83,10},-488618388620476531LL);
            chest({10,83,12},-6479815566351600087LL);
            chest({8,83,10},9052592840990276635LL);
            require(field->palette()[cells.at((83+64)*256+170)].is(BlockType::pressure_plate),
                    "vault pressure plate");
            unsigned relics=0;
            for (ChunkPos tile : {ChunkPos{},ChunkPos{1,0},ChunkPos{0,1},ChunkPos{1,1}}) {
                for (const auto& [p,box] : field->initial_blocks(tile,field->column(tile))) {
                    if (!box.treasure) continue;
                    require(box.valid_treasure() && box.treasure->table=="minecraft:archaeology/desert_pyramid" &&
                            box.treasure->seed==protocol::pack_position({p.x,p.y,p.z}),"buried loot stays local");
                    ++relics;
                }
            }
            require(relics>=6 && relics<=8 && prior==field->column({1,0}),"one deposit across the seam");
        }
    }
}

CIRCUIT_TEST("mineshaft passages, supports and loot devices use a stable owner") {
    for (auto version : {"java-1.21.4","java-1.21.8"}) for (bool mesa : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version,portal_rules);
        DensityPack pack;
        trial_sample::configure(pack,false,14);
        pack.replace(pack.settings,R"("sea_level":-64)",R"("sea_level":63)");
        pack.replace(pack.shape,R"("to_y":160)",R"("to_y":256)");
        pack.files[jigsaw::frame] = R"({"type":"minecraft:mineshaft","step":"underground_structures",
            "biomes":["minecraft:plains","minecraft:desert"],"mineshaft_type":"normal","spawn_overrides":{}})";
        if (mesa) pack.replace(jigsaw::frame,"\"normal\"","\"mesa\"");
        pack.save();
        const auto field = ship_sample::make(pack,bundle).value();
        const auto source = field->structures();
        const auto pending = source->initial({}).value();
        const auto& index = pending.structures();
        const auto& parts = index.start("lab:frame")->pieces;
        const int y = mesa ? 66 : 14;
        require(parts.size()==183 && parts[0].id=="minecraft:msroom" && parts[0].orientation==-1 &&
                parts[0].box==StructureBox{{2,y,2},{12,y+5,11}} && parts[1].id=="minecraft:mscorridor" &&
                parts[1].box==StructureBox{{3,y+1,12},{5,y+3,21}} &&
                parts[5].box==StructureBox{{-28,y+2,33},{-24,y+8,37}} &&
                parts[5].id=="minecraft:mscrossing" && parts[5].orientation==-1 && parts[5].depth==5,
                "central room, main rail gallery and two-level branch");
        require(!marker(index,18,"hps") && parts[18].spider_corridor && !parts[1].spider_corridor,
                "only spider passages own devices");
        if (mesa) continue;
        const BlockPos seat{-16,16,35};
        const auto tile = chunk_of(seat);
        const auto near = field->column(tile);
        const auto boxes = field->initial_blocks(tile,near);
        require(boxes.at(seat).spawner && boxes.at(seat).spawner->mob==SpawnerMob::cave_spider,"single cave spider cage");
        const auto first = source->column(tile,empty).value();
        const auto& marked = first.origins.at(ChunkPos{}).structures();
        require(marker(marked,18,"hps") && !marker(marked,28,"hps"),"advance only the installed cage");
        require(!index.settle_devices(bundle,{{"lab:frame",{18}}},{-2,2}) &&
                !marked.settle_devices(bundle,{{"lab:frame",{18}}},tile),"edge and repeat do not place a second cage");
        const auto resumed = ship_sample::resume(*source, {}, first.origins.at(ChunkPos{})).value();
        require(marker(resumed.index,18,"hps") && field->column(tile)==near,"edge-first continuation");
        const auto cars = field->initial_entities({0,-1});
        require(std::ranges::any_of(cars,[](const auto& e) {
            if (e.kind!=EntityKind::minecart || block_of(e.position)!=BlockPos{0,15,-2}) return false;
            const auto& cart = e.minecart().load;
            return cart && cart->loot.key=="minecraft:chests/abandoned_mineshaft" &&
                   cart->loot.seed==3500381015906692600LL && cart->valid();
        }),"abandoned chest cart has a sealed table");
    }
}

CIRCUIT_TEST("stronghold branches and room devices retain their source column across seams") {
    for (const auto* name : {"java-1.21.4","java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(name,portal_rules);
        DensityPack pack;
        trial_sample::configure(pack,false,16);
        pack.replace(pack.settings,R"("sea_level":-64)",R"("sea_level":63)");
        pack.replace(pack.shape,R"("to_y":160)",R"("to_y":256)");
        pack.files[jigsaw::frame] = R"({"type":"minecraft:stronghold","step":"surface_structures",
            "biomes":["minecraft:plains","minecraft:desert"],"terrain_adaptation":"bury","spawn_overrides":{}})";
        pack.save();
        const auto field = ship_sample::make(pack,version).value();
        const auto source = field->structures();
        const auto pending = source->initial({}).value();
        const auto& index = pending.structures();
        const auto& sections = index.start("lab:frame")->pieces;
        require(sections.size()==221 && sections[0].box == StructureBox{{2,-11,2},{6,-1,6}} &&
            sections[0].id=="minecraft:shstart" && sections[0].orientation==0 && sections[1].id=="minecraft:sh5c" &&
            sections[13].box == StructureBox{{-49,-9,10},{-34,-2,20}} && sections[13].depth==6 &&
            sections[13].orientation==1 && sections[13].id=="minecraft:shpr","origin, fork and gateway");
        const BlockPos spawner{-40,-6,15};
        const auto tile = chunk_of(spawner);
        require(sections[13].fortress_device()==spawner && !marker(index,13,"Mob"),"pending silverfish");
        const auto cells = field->column(tile);
        const auto objects = field->initial_blocks(tile,cells);
        require(objects.at(spawner).spawner && objects.at(spawner).spawner->mob==SpawnerMob::silverfish,
            "silverfish in the portal room");
        const auto frames = registry::find_block(version.schema.content_release,"minecraft:end_portal_frame").value();
        const auto check = [&](BlockPos pos,const char* facing,bool filled) {
            const auto grid = field->column(chunk_of(pos));
            const auto i = (pos.y-field->shape().min_y)*256+(pos.z&15)*16+(pos.x&15);
            const auto raw = physics::registry_state_of(field->palette()[grid.at(i)]).value();
            const std::array props{registry::Property{"facing",facing},registry::Property{"eye",filled?"true":"false"}};
            require(raw==registry::state_of(frames,props).value(),"inward frame and per-column eye");
        };
        for (int i=-1; i<=1; ++i) {
            check({-44+i,-6,13},"south",i==1);
            check({-44+i,-6,17},"north",false);
            check({-46,-6,15+i},"east",false);
            check({-42,-6,15+i},"west",false);
        }
        struct Sample { BlockPos pos; const char* name; std::int64_t seed; };
        constexpr Sample boxes[]{
            {{-12,-7,16},"corridor",1546467373378431169LL},{{-25,-7,-8},"corridor",1980184733263941508LL},
            {{-14,-1,36},"library",5848187943555778748LL},{{-23,-6,40},"library",-9024355679737956095LL},
            {{-57,-13,-34},"crossing",1163376677963518663LL},{{-51,-13,-51},"crossing",632673505317861857LL}};
        for (const auto& entry : boxes) {
            const auto key = chunk_of(entry.pos);
            const auto items = field->initial_blocks(key,field->column(key));
            const auto& chest = items.at(entry.pos);
            require(chest.valid_loot() && chest.loot.seed == entry.seed &&
                    chest.loot.key == std::string("minecraft:chests/stronghold_")+entry.name,"stronghold loot cursor");
        }
        const auto split = source->column(tile,empty).value();
        const auto& edge = split.origins.at(ChunkPos{}).structures();
        require(marker(edge,13,"Mob") && !marker(edge,5,"Chest"),"only completed devices change");
        const auto first = index.settle_devices(version,{{"lab:frame",{5}}},{-1,1}).value();
        require(marker(first,5,"Chest") && !first.settle_devices(version,{{"lab:frame",{5}}},{-1,1}) &&
                !index.settle_devices(version,{{"lab:frame",{13}}},{-3,1}),"opposite chest flag and exact tile");
        const auto after = ship_sample::resume(*source, {}, split.origins.at(ChunkPos{})).value();
        require(marker(after.index,13,"Mob") && field->column(tile)==cells,"edge-first restore");
    }
}

CIRCUIT_TEST("a seed 543209 fortress has two blaze galleries and six sealed chests") {
    // Recorded from both official servers with an isolated placement
    // at the origin and no nearby start. The structure id is lab:frame.
    for (const auto* name : {"java-1.21.4","java-1.21.8"}) {
        const auto& version = **BundleRegistry::select_for_replay(name,portal_rules);
        DensityPack pack;
        keep(pack);
        const auto field = ship_sample::make(pack,version).value();
        const auto source = field->structures();
        const auto pending = source->initial({}).value();
        const auto& index = pending.structures();
        const auto& sections = index.start("lab:frame")->pieces;
        require(sections.size()==91 && sections[0].box == StructureBox{{2,59,2},{20,68,20}} &&
                sections[0].id=="minecraft:nebcr" && sections[0].orientation==0 &&
                sections[11].box == StructureBox{{51,62,9},{55,68,13}} && sections[11].depth==5 &&
                sections[11].orientation==3 && sections[11].id=="minecraft:nescrt","gallery graph");
        for (std::size_t i : {11,48,63,73,84,87}) require(marker(index,i,"Chest"),"reserved gallery chest");
        for (const auto& p : std::array<BlockPos,2>{{{-4,67,11},{34,73,75}}}) {
            const auto key = chunk_of(p);
            const auto boxes = field->initial_blocks(key,field->column(key));
            require(boxes.at(p).spawner && boxes.at(p).spawner->mob==SpawnerMob::blaze,"placed blaze spawner");
        }
        struct Treasure { BlockPos pos; std::int64_t seed; };
        constexpr Treasure treasures[]{
            {{7,50,54},-552258961568779022LL},{{22,50,8},1654162956033611517LL},
            {{54,64,10},9017146796618859900LL},{{54,64,32},-8472335360314873555LL},
            {{57,64,32},7739460827015652282LL},{{108,80,5},-3743368418704642741LL}};
        for (const auto& item : treasures) {
            const auto key = chunk_of(item.pos);
            const auto boxes = field->initial_blocks(key,field->column(key));
            const auto& chest = boxes.at(item.pos);
            require(chest.valid_loot() && chest.loot.seed==item.seed &&
                    chest.loot.key=="minecraft:chests/nether_bridge","clipped decoration order");
        }
        const ChunkPos west{-1,0};
        const auto split = source->column(west,empty).value();
        const auto& owner = split.origins.at(ChunkPos{});
        require(!marker(index,2,"Mob") && marker(owner.structures(),2,"Mob") &&
                marker(owner.structures(),11,"Chest"),"only the device in the requested column advanced");
        const auto resumed = ship_sample::resume(*source, {}, owner).value();
        const auto owner_first = source->column({},empty).value();
        const auto lookup = [&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p==ChunkPos{}) return owner_first.index;
            return {};
        };
        auto outside = source->column(west,lookup).value();
        std::size_t budget=16u<<20;
        const auto no_partial = [](ChunkPos) -> const PendingStructureColumn* { return nullptr; };
        require(outside.prepare(version,DimensionId::overworld,west,lookup,no_partial,budget) &&
                outside.adjustments.at(ChunkPos{}).after==resumed.index &&
                !resumed.index.settle_devices(version,{{"lab:frame",{2}}},west) &&
                !index.settle_devices(version,{{"lab:frame",{2}}},{}),"convergent device progress");

        const auto saved = [&](ChunkPos p) -> const ColumnStructures* {
            return p==ChunkPos{} ? &resumed.index : nullptr;
        };
        const auto* monsters = source->saved_population(split.index,{-4,67,11},Category::monster,saved);
        const auto type = registry::find_block(version.schema.content_release,"minecraft:nether_bricks").value();
        const auto raw = registry::block(type).default_state;
        const auto bricks = physics::modeled_state_of(raw).value_or(BlockState::registered(raw));
        require(monsters && monsters->total==28 &&
                !source->saved_population(split.index,{-4,64,6},Category::monster,saved) &&
                source->saved_population(split.index,{-4,64,6},Category::monster,saved,bricks)==monsters &&
                !source->saved_population(split.index,{-9,64,6},Category::monster,saved,bricks) &&
                !source->saved_population(split.index,{-4,67,11},Category::creature,saved,bricks),
                "bridge blocks only extend the monster pool between pieces");
    }
}
} // namespace
} // namespace circuit::test
