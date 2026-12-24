// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/scenario.hpp"
#include "../support/trial_layout.hpp"
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::test {
namespace {
using ship_sample::empty;
using ship_sample::make;
using Category = BiomePopulation::Category;

void archaeology_pack(DensityPack& pack, const VersionBundle& bundle, bool flooded) {
    trial_sample::configure(pack,false,16);
    if (flooded) pack.replace(pack.settings,R"("sea_level":-64)",R"("sea_level":60)");
    auto& definition = pack.files[jigsaw::frame];
    definition = R"({"type":"minecraft:jigsaw","step":"underground_structures",
        "biomes":["minecraft:plains","minecraft:desert"],"terrain_adaptation":"bury","spawn_overrides":{},
        "size":7,"start_pool":"lab:sample","max_distance_from_center":80,"use_expansion_hack":false,
        "project_start_to_heightmap":"WORLD_SURFACE_WG","start_height":{"absolute":)" +
        std::to_string(flooded ? -15 : 8) + "}}";
    trial_sample::pool(pack,"sample","sample",true);
    pack.files[trial_sample::gate] = R"({"values":["minecraft:gravel"]})";
    const auto cap = [](int count, std::string variant) {
        return R"({"processor_type":"minecraft:capped","limit":)" + std::to_string(count) +
            R"(,"delegate":{"processor_type":"minecraft:rule","rules":[{
              "input_predicate":{"predicate_type":"minecraft:tag_match","tag":"lab:preserve"},
              "location_predicate":{"predicate_type":"minecraft:always_true"},
              "output_state":{"Name":"minecraft:suspicious_gravel","Properties":{"dusted":"0"}},
              "block_entity_modifier":{"type":"minecraft:append_loot","loot_table":"minecraft:archaeology/trail_ruins_)" +
            variant + R"("}}]}})";
    };
    pack.files[trial_sample::operator_rules] = R"({"processors":[)" + cap(6,"common") + "," + cap(3,"rare") + "]}";
    pack.save();
    trial_sample::Pattern room;
    for (int x = 0; x <= 30; ++x) room.add({x,1,1},x%5 ? "gravel" : "air",{});
    room.save(pack,bundle,"sample",{31,3,2});
}

CIRCUIT_TEST("a capped dig crosses two columns without splitting its quota or depending on load direction") {
    // Both official builds, seed 543209. Air is interleaved in the
    // authored input. These are the stored, still-unopened tables and seeds.
    struct Find { int x; bool rare; std::int64_t seed; };
    constexpr Find hills[]{{-28,false,7383257731552031666LL},{-27,false,35494554217551311LL},
        {-24,true,-8605235892509452031LL},{-23,false,-4150857371088067794LL},{-21,false,1302474719522098568LL},
        {-17,true,-6095885561754113187LL},{-12,true,-6633416507532810446LL},{-4,false,2025349026398178552LL},
        {-3,false,-5501126119143063902LL}};
    constexpr Find lake[]{{-29,false,-7800394451730487304LL},{-26,false,-5529773735995659129LL},
        {-24,false,6827314258765071304LL},{-23,true,3075258960060709217LL},{-21,false,-6677990611905602900LL},
        {-14,false,-6045818677741395659LL},{-9,true,-5341539932449542453LL},{-8,true,-8936706397927864840LL},
        {-1,false,245299421765127027LL}};
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) for (const bool flooded : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        archaeology_pack(pack,bundle,flooded);
        const auto y = flooded ? 45 : 56;
        const auto& expected = flooded ? lake : hills;
        for (bool reverse : {false,true}) {
            const auto source = make(pack,bundle).value();
            std::size_t finds{};
            for (bool far : {reverse,!reverse}) {
                const ChunkPos bank{far ? -2 : -1,-1};
                const auto cells = source->column(bank);
                const auto objects = source->initial_blocks(bank,cells);
                finds += objects.size();
                for (const auto& item : expected) {
                    const BlockPos p{item.x,y,-1};
                    if (chunk_of(p) != bank) continue;
                    const auto& dig = objects.at(p).treasure;
                    require(dig && dig->seed == item.seed && dig->table ==
                        (item.rare ? "minecraft:archaeology/trail_ruins_rare" :
                                     "minecraft:archaeology/trail_ruins_common"), "position-seeded find");
                }
            }
            require(finds == 9,"one budget per structure piece");
            const auto split = source->structures()->column({-2,-1},empty).value();
            const auto& start = split.origins.at(ChunkPos{}).structures();
            const auto* frame = start.start("lab:frame");
            require(frame && frame->pieces.size()==1 &&
                    frame->pieces.front().box == StructureBox{{-30,y-1,-1},{0,y+1,0}}, "projected ground level");
            protocol::Reader in(start.bytes());
            const auto tag = protocol::nbt::read_network(in).value();
            require(!tag.find("starts")->find("lab:frame")->find("Children")->items().at(0).find("liquid_settings"),
                    "default liquid policy is implicit on disk");
        }
    }
}

CIRCUIT_TEST("malformed archaeology delegates cannot install a partial buried program") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8",portal_rules);
    for (const auto& [from,to] : std::array<std::pair<const char*,const char*>,6>{
        {{"lab:preserve","lab:missing"},{"\"limit\":6","\"limit\":-1"},{"\"dusted\":\"0\"","\"dusted\":\"2\""},
         {"minecraft:append_loot","minecraft:clear"},{"minecraft:suspicious_gravel","minecraft:chest"},
         {"minecraft:always_true","minecraft:random_block_match"}}}) {
        DensityPack pack;
        archaeology_pack(pack,bundle,false);
        pack.replace(trial_sample::operator_rules,from,to);
        pack.save();
        require(!make(pack,bundle),"reject unsafe capped processor");
    }
}

void deep_pack(DensityPack& pack) {
    trial_sample::configure(pack,false,16);
    pack.files[jigsaw::frame] = R"({"type":"minecraft:jigsaw","step":"underground_decoration",
        "biomes":["minecraft:plains","minecraft:desert"],"terrain_adaptation":"beard_box",
        "spawn_overrides":{"monster":{"bounding_box":"full","spawns":[]}},
        "size":7,"start_pool":"lab:sample","max_distance_from_center":116,"use_expansion_hack":false,
        "start_jigsaw_name":"lab:anchor","start_height":{"absolute":-27}})";
    trial_sample::pool(pack,"sample","sample");
}

void anchor(trial_sample::Pattern& room) {
    room.port({6,7,4},"up_north","minecraft:empty","minecraft:gold_block","aligned",0,0,"lab:anchor");
}

CIRCUIT_TEST("deep jigsaws use a rotated named anchor, shared spawn envelope and step seven chests") {
    // A self-authored room and a smaller annex in the two official releases.
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        deep_pack(pack);
        trial_sample::pool(pack,"cap","cap");
        pack.save();
        trial_sample::Pattern room, annex;
        anchor(room);
        room.port({8,1,8},"east_up","lab:cap","minecraft:gold_block");
        trial_sample::chest(room,{2,1,3});
        room.add({4,2,2},"stone",{});
        room.save(pack,bundle,"sample",{9,10,13});
        annex.port({0,1,1},"west_up","minecraft:empty","minecraft:gold_block");
        trial_sample::chest(annex,{3,0,1});
        annex.save(pack,bundle,"cap",{4,4,4});

        const auto source = make(pack,bundle).value();
        const auto program = source->structures();
        const ChunkPos away{-1,-1};
        const auto split = program->column(away,empty).value();
        const auto& start = split.origins.at(ChunkPos{}).structures();
        const auto* frame = start.start("lab:frame");
        require(frame && frame->pieces.size()==2 &&
                frame->pieces[0].box == StructureBox{{-2,-35,-8},{6,-26,4}} &&
                frame->pieces[1].box == StructureBox{{-6,-35,-6},{-3,-32,-3}},"offset before expansion");
        const auto lookup = [&](ChunkPos p) -> const ColumnStructures* {
            return p==ChunkPos{} ? &start : nullptr;
        };
        const BlockPos gap{-5,-30,-2};
        const auto* blocked = program->saved_population(split.index,gap,Category::monster,lookup);
        require(!frame->contains(gap) && blocked && !blocked->total &&
                !program->saved_population(split.index,gap,Category::creature,lookup) &&
                !program->saved_population(split.index,{-5,-10,-2},Category::monster,lookup),
                "full spawn bounds cover gaps between chambers");
        const auto far = source->initial_blocks(away,source->column(away));
        const auto near = source->initial_blocks({},source->column({}));
        require(far.at({-6,-35,-4}).loot.seed == 91700074120718073LL &&
                near.at({4,-34,1}).loot.seed == 4366996633031370482LL, "per-column deep decoration stream");

        pack.replace(jigsaw::frame,"lab:anchor","lab:absent");
        pack.save();
        const auto missing = make(pack,bundle).value()->structures()->predict({}).value();
        require(missing.empty(),"no fallback to the root corner for a missing start connector");
    }
}

CIRCUIT_TEST("deep room weathering preserves untagged devices and a stocked furnace") {
    using trial_sample::Tag;
    using trial_sample::TagType;
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        deep_pack(pack);
        trial_sample::pool(pack,"sample","sample",true);
        pack.files[trial_sample::gate] = R"({"values":["minecraft:gold_block"]})";
        pack.files["data/lab/tags/block/keep.json"] = R"({"values":["minecraft:bedrock"]})";
        pack.files[trial_sample::operator_rules] = R"({"processors":[
            {"processor_type":"minecraft:block_rot","integrity":0,"rottable_blocks":"#lab:preserve"},
            {"processor_type":"minecraft:protected_blocks","value":"#lab:keep"}]})";
        pack.save();
        trial_sample::Pattern room;
        anchor(room);
        auto data = [](std::string type) {
            auto tag = Tag::compound();
            tag.set("id",Tag::string("minecraft:"+type));
            return tag;
        };
        auto meter = data("comparator");
        meter.set("OutputSignal",Tag::int_(7));
        room.add({1,1,1},"comparator",{{"mode","compare"},{"powered","true"},{"facing","south"}},meter);
        room.add({2,1,1},"sculk_sensor",{{"power","0"},{"waterlogged","false"},{"sculk_sensor_phase","inactive"}},
                 data("sculk_sensor"));
        room.add({3,1,1},"skeleton_skull",{{"rotation","3"},{"powered","false"}},data("skull"));
        auto stove = data("furnace");
        for (const auto* key : {"lit_total_time","lit_time_remaining","cooking_time_spent"})
            stove.set(key,Tag::short_(0));
        stove.set("cooking_total_time",Tag::short_(200));
        stove.set("RecipesUsed",Tag::compound()).set("minecraft:deepslate",Tag::int_(24));
        auto& item = stove.set("Items",Tag::list(TagType::compound)).push(Tag::compound());
        item.set("id",Tag::string("minecraft:deepslate"));
        item.set("count",Tag::int_(24));
        item.set("Slot",Tag::byte(2));
        room.add({4,1,1},"furnace",{{"lit","false"},{"facing","north"}},stove);
        room.add({5,1,1},"gold_block",{});
        room.save(pack,bundle,"sample",{9,10,13});

        const auto source = make(pack,bundle).value();
        const auto cells = source->column({});
        const auto objects = source->initial_blocks({},cells);
        const auto& furnace = objects.at({2,-34,3});
        require(objects.at({5,-34,3}).signal==7 && objects.at({4,-34,3}).sensor &&
                objects.at({4,-34,3}).valid_sensor() && !objects.at({3,-34,3}).saved.empty(),
                "typed comparator, sensor and skull payloads");
        require(furnace.slots.at(2).count==24 && furnace.cook_total==200 && furnace.recipes_used.size()==1 &&
                furnace.recipes_used.front().first=="minecraft:deepslate" &&
                furnace.recipes_used.front().second==24,"smelting history and output inventory");
        const auto state = [&](int x) {
            const auto slot = cells.at((-34-source->shape().min_y)*256+3*16+x);
            return registry::notation(physics::registry_state_of(source->palette()[slot]).value());
        };
        require(state(3).contains("rotation=11") && state(1)=="minecraft:stone","skull bearing and tagged rot");
    }
}

CIRCUIT_TEST("a generated spawner must retain a single matching potential and all timer bounds") {
    using trial_sample::Tag;
    using trial_sample::TagType;
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8",portal_rules);
    for (unsigned change = 0; change < 4; ++change) {
        DensityPack pack;
        deep_pack(pack);
        pack.save();
        trial_sample::Pattern room;
        anchor(room);
        auto tag = Tag::compound();
        tag.set("id", Tag::string("minecraft:mob_spawner"));
        tag.set("Delay",Tag::short_(0));
        tag.set("MinSpawnDelay",Tag::short_(200));
        tag.set("MaxSpawnDelay",Tag::short_(change==1 ? 199 : 800));
        tag.set("SpawnCount",Tag::short_(4));
        tag.set("MaxNearbyEntities",Tag::short_(6));
        tag.set("RequiredPlayerRange",Tag::short_(16));
        tag.set("SpawnRange",Tag::short_(4));
        auto data = Tag::compound();
        data.set("entity",Tag::compound()).set("id",Tag::string("minecraft:magma_cube"));
        tag.set("SpawnData",data);
        if (change==2) data.set("entity",Tag::compound()).set("id",Tag::string("minecraft:blaze"));
        auto& option = tag.set("SpawnPotentials",Tag::list(TagType::compound)).push(Tag::compound());
        option.set("data",data);
        option.set("weight",Tag::int_(change==3 ? 2 : 1));
        room.add({2,1,1},"spawner",{},tag);
        room.save(pack,bundle,"sample",{9,10,13});
        auto source = make(pack,bundle);
        if (change) require(!source,"reject lossy spawner data");
        else {
            const auto boxes = source.value()->initial_blocks({},source.value()->column({}));
            const auto& box = boxes.at({4,-34,3});
            require(box.spawner && box.valid_spawner() && !box.spawner->delay &&
                    box.spawner->mob == SpawnerMob::magma_cube,"one live cage");
        }
    }
}

CIRCUIT_TEST("underground jigsaws join vertical, internal and external pieces in both height modes") {
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) for (const bool varying : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        trial_sample::layout(pack,bundle,varying);
        const auto source = make(pack,bundle).value();
        const auto program = source->structures();
        const ChunkPos bank{varying ? 0 : -1,-1};
        const auto split = program->column(bank,empty).value();
        require(split.origins.contains(ChunkPos{}) && split.writes.empty(), "retain the unopened origin");
        const auto& start = split.origins.at(ChunkPos{}).structures();
        const auto* frame = start.start("lab:frame");
        require(frame && frame->pieces.size()==5, "one root plus cap, base, detail, extension");
        const auto& pieces = frame->pieces;
        const int anchor = varying ? -36 : 2;
        require(pieces[0].box == (varying ? StructureBox{{0,-37,-8},{8,-31,0}} :
                                            StructureBox{{-8,1,-8},{0,7,0}}) &&
                pieces[1].box.low.y == anchor+6 && pieces[2].box.high.y == anchor-2 &&
                pieces[0].box.contains(pieces[3].box.low) && pieces[0].box.contains(pieces[3].box.high) &&
                !pieces[0].box.contains(pieces[4].box.low), "official bounds on the authored five-piece sample");

        protocol::Reader input(start.bytes());
        const auto data = protocol::nbt::read_network(input).value();
        const auto& children = data.find("starts")->find("lab:frame")->find("Children")->items();
        const int delta[]{7,-2,1,1};
        for (int i=0; i<4; ++i) {
            const auto& a = children[0].find("junctions")->items().at(i);
            const auto& b = children[i+1].find("junctions")->items().at(0);
            require(a.find("delta_y")->integer()==delta[i] && b.find("delta_y")->integer()==-delta[i] &&
                    a.find("source_ground_y")->integer()==anchor &&
                    b.find("source_ground_y")->integer()==anchor + (i==0 ? -1 : i==1 ? 1 : 0),
                    "directed vertical ground adjustments");
        }
        require(children[4].find("pool_element")->find("location")->text()==
                    (varying ? "lab:outside2" : "lab:outside") &&
                children[4].find("liquid_settings")->text()=="ignore_waterlogging",
                "positional aliases do not consume the assembly stream");
        const auto cells = source->column(bank);
        const auto objects = source->initial_blocks(bank,cells);
        const BlockPos chest{varying ? 4 : -4,anchor,-4};
        const auto& loot = objects.at(chest).loot;
        require(loot.key=="minecraft:chests/trial_chambers/supply" &&
                loot.seed==(varying ? -5572051260130162502LL : 7047400314175714745LL),
                "clipped chest uses the step-three stream of its own column");
        const auto pending = [&](ChunkPos p) -> const ColumnStructures* {
            return p==ChunkPos{} ? &start : nullptr;
        };
        const auto* pool = program->saved_population(split.index,chest,Category::monster,pending);
        const auto missing = [](ChunkPos) -> const ColumnStructures* { return nullptr; };
        require(pool && !pool->total && !program->saved_population(split.index,chest,Category::creature,pending) &&
                !program->saved_population(split.index,chest,Category::monster,missing) &&
                !program->saved_population(split.index,{chest.x,anchor+12,chest.z},Category::monster,pending),
                "a stored piece suppresses only the selected pool, never the surrounding relief");
        const auto resumed = ship_sample::resume(*program, {}, split.origins.at(ChunkPos{})).value();
        const auto prior = [&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p==ChunkPos{}) return resumed.index;
            return {};
        };
        require(resumed.index==program->column({},empty).value().index &&
                program->column(bank,prior).value().index==split.index && source->initial_blocks(bank,cells)==objects,
                "reversing the generation order keeps references and deferred loot stable");
    }
}

CIRCUIT_TEST("underground graph validation covers unused alias choices, cyclic fallbacks and shape bounds") {
    for (const auto* id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        for (int error=0; error<7; ++error) {
            DensityPack pack;
            trial_sample::layout(pack,bundle,true);
            constexpr auto top = "data/lab/worldgen/template_pool/cap.json";
            if (error==0) pack.replace(jigsaw::frame,"lab:outside2","lab:missing");
            if (error==1) pack.replace(jigsaw::frame,"lab:outside2","lab:append");
            if (error==2) pack.replace(jigsaw::frame,"116","117");
            if (error==3) pack.replace(jigsaw::frame,"-40","-56");
            if (error==4) pack.replace(jigsaw::frame,"ignore_waterlogging","invalid");
            if (error==5) pack.replace(top,"minecraft:empty","lab:missing");
            if (error==6) pack.replace(top,"minecraft:empty","lab:cap");
            pack.save();
            auto result = make(pack,bundle);
            if (error==6) require(result && (*result)->structures()->initial({}).has_value(),
                                  "self-referencing fallback has finite expansion");
            else require(!result, "reject unsupported trial graph before first decoration");
        }
    }
}
} // namespace
} // namespace circuit::test
