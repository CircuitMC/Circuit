// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/mine_loot.hpp"
#include "../support/ship_pack.hpp"
#include "../support/jigsaw_socket.hpp"
#include "../oracle/oracle_engine.hpp"
#include <circuit/runtime/strict.hpp>
#include <cmath>
#include "../support/scenario.hpp"
#include "../support/structure_fixture.hpp"
#include "../../src/server/structure_program.hpp"
#include "../../src/storage/columns.hpp"
#include <circuit/gameplay/items.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::storage;
namespace codec = circuit::storage::detail;
namespace server = circuit::server;
namespace protocol = circuit::protocol;
constexpr auto primary = DimensionId::overworld;
constexpr ChunkPos column{1,1}, source{2,1};

Checkpoint pristine(const VersionBundle& bundle, const StructureProgram& recipe) {
    const auto birth = recipe.column(column, [](ChunkPos) -> std::optional<ColumnStructures> { return {}; }).value();
    Checkpoint c{std::string(bundle.id), std::string(portal_rules), jigsaw::seed, {}, {}};
    c.state.entity_namespace = circuit::entity::Uuid{276, 19};
    c.state.next_entity_id = 1;
    auto& level = c.state.level(primary);
    level.pending_structures = birth.origins;
    level.chunks.push_back({.pos = column, .generation = 1, .inhabited_time = 42, .structures = birth.index});
    auto& actor = level.entities.emplace_back();
    actor.id = {c.state.next_entity_id++};
    actor.uuid = {276, 132};
    actor.position = {20.5, 70, 20.5};
    actor.item().stack = {items::stone, 3};
    std::map<BlockPos, std::uint32_t> blocks;
    for (int x = 16; x < 32; ++x) for (int y = -64; y < 64; ++y)
        for (int z = 16; z < 32; ++z) blocks.emplace(BlockPos{x,y,z}, circuit::gameplay::blocks::stone().raw());
    for (const auto& [pos, state] : birth.writes) {
        if (state.is_air()) blocks.erase(pos);
        else blocks[pos] = state.raw();
    }
    level.blocks.assign(blocks.begin(), blocks.end());
    c.state.level(DimensionId::the_end).chunks.push_back({.pos = {3,-1}, .generation = 1});
    return c;
}

CIRCUIT_TEST("superflat monuments retain their substrate at the elder spawn and refuse flooded layers") {
    using namespace circuit::gameplay;
    const auto unseen=[](ChunkPos) -> std::optional<ColumnStructures> { return {}; };
    for (auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle=**BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        pack.files["data/lab/worldgen/structure/frame.json"]=R"({
            "type":"minecraft:ocean_monument","biomes":["minecraft:plains"],
            "step":"surface_structures","spawn_overrides":{}})";
        pack.files["data/lab/worldgen/structure_set/frame.json"]=R"({
            "structures":[{"structure":"lab:frame","weight":1}],
            "placement":{"type":"minecraft:random_spread","spacing":7,"separation":6,"salt":94251327}})";
        pack.files["data/minecraft/tags/worldgen/biome/required_ocean_monument_surrounding.json"]=
            R"({"values":["minecraft:plains"]})";
        pack.save();
        const auto data=jigsaw::load(bundle,pack);
        const std::vector<std::string> sets{"lab:frame"};
        const FlatLayers layers{{"minecraft:stone",96}};
        // Flat layers hold no fluid (docs/SERVER.md), so there is no flooded
        // source for a monument to keep.
        auto flooded=layers;
        flooded.push_back({"minecraft:water",31});
        require(!expand_flat_layers(bundle,flooded) &&
                !server::flat_structure_program(bundle,jigsaw::seed,data,"minecraft:plains",63,sets,flooded),
                "flooded layers are not a flat world");
        {
            const auto profile=server::flat_structure_program(bundle,jigsaw::seed,data,"minecraft:plains",
                                                              32,sets,layers).value();
            constexpr ChunkPos roof{-1,-1};
            constexpr BlockPos guard{-1,53,-1};
            auto edit=profile->column(roof,unseen).value();
            require(edit.accepts(bundle,primary,roof) && edit.elders==std::vector<BlockPos>{guard} &&
                    edit.writes.at(guard).is_air(),
                    "one elder with original medium");
            edit.elders.push_back(guard);
            require(!edit.accepts(bundle,primary,roof),"duplicate elder rejected");
            edit.elders.back().x=0;
            require(!edit.accepts(bundle,primary,roof),"foreign elder rejected");
        }
    }
}

CIRCUIT_TEST("shallow flat deserts clip buried devices and an edge-first load keeps the same treasure") {
    using namespace circuit::gameplay;
    const auto unseen = [](ChunkPos) -> std::optional<ColumnStructures> { return {}; };
    constexpr ChunkPos start{19,2}, other{20,2};
    for (const auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        pack.files["data/minecraft/worldgen/structure/desert_pyramid.json"] = R"({
            "type":"minecraft:desert_pyramid","biomes":["minecraft:desert"],
            "step":"surface_structures","spawn_overrides":{}})";
        pack.files["data/minecraft/worldgen/structure_set/desert_pyramids.json"] = R"({
            "structures":[{"structure":"minecraft:desert_pyramid","weight":1}],
            "placement":{"type":"minecraft:random_spread","spacing":32,"separation":8,"salt":14357617}})";
        pack.save();
        const auto data = jigsaw::load(bundle,pack);
        const std::vector<std::string> sets{"minecraft:desert_pyramids"};
        for (int height : {4,128}) {
            const FlatLayers layers{{"minecraft:stone",height}};
            const auto profile=server::flat_structure_program(bundle,0,data,"minecraft:desert",height-64,sets,layers).value();
            const auto edge=profile->column(other,unseen).value();
            const auto root=profile->column(start,unseen).value();
            const auto back=ship_sample::resume(*profile, start, edge.origins.at(start)).value();
            require(root.writes==back.writes && root.objects==back.objects && root.index==back.index,
                    "the ground survey is independent of first arrival");
            unsigned chests=0,sand=0;
            for (const auto* part : {&root,&edge}) for (const auto& [p,device] : part->objects) {
                const auto box=device.initial();
                require(p.y>=-64 && device.fits(part->writes.at(p)), "inside world and consistent host");
                if (box.treasure) ++sand;
                if (box.loot) ++chests;
            }
            require(sand && chests==(height==4 ? 0u : 4u),"only in-bounds rewards");
            if (height==128) require(root.objects.at({312,53,42}).seed==-7416484483904478001LL,
                                     "west chest of the seed zero desert");
        }
    }
}

CIRCUIT_TEST("flat mineshafts carve first and preserve ownership of cages and abandoned chest carts") {
    using namespace circuit::gameplay;
    const auto missing = [](ChunkPos) -> std::optional<ColumnStructures> { return {}; };
    constexpr ChunkPos start{-20,-12}, edge{-21,-15};
    constexpr BlockPos cell{-327,15,-225};
    constexpr std::int64_t seed = -4052895306960258013LL;
    for (const auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack, directory;
        pack.files["data/minecraft/worldgen/structure/mineshaft.json"] = R"({
            "type":"minecraft:mineshaft","biomes":["minecraft:plains"],"step":"underground_structures",
            "spawn_overrides":{},"terrain_adaptation":"none","mineshaft_type":"normal"})";
        pack.files["data/minecraft/worldgen/structure_set/mineshafts.json"] = R"({
            "structures":[{"structure":"minecraft:mineshaft","weight":1}],
            "placement":{"type":"minecraft:random_spread","frequency_reduction_method":"legacy_type_3",
                         "frequency":0.004,"spacing":1,"separation":0,"salt":0}})";
        pack.save();
        const std::vector<std::string> sets{"minecraft:mineshafts"};
        const auto data = jigsaw::load(bundle,pack);
        const FlatLayers layers{{"minecraft:stone",128}};
        const auto profile = server::flat_structure_program(bundle,0,data,jigsaw::plain,64,sets,layers).value();
        const auto initial = profile->initial(start).value();
        const auto* root = initial.structures().start("minecraft:mineshaft");
        require(root && root->pieces.size()==119 &&
                root->pieces[0].box==StructureBox{{-318,16,-190},{-309,20,-182}}, "normal mine at seed zero");
        const auto birth = profile->column(edge,missing).value();
        require(birth.carts == std::vector<StructureCart>{{cell,seed}} && birth.writes.at(cell).is(BlockType::rail),
                "sealed minecart seats and coordinates");
        auto orphan = birth;
        orphan.carts[0].cell.x += 16;
        require(!orphan.accepts(bundle,primary,edge),"reject a vehicle crossing the ownership boundary");
        const auto resumed = profile->column(edge,[&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p==start) return initial.structures();
            return {};
        }).value();
        require(resumed.writes==birth.writes && resumed.carts==birth.carts, "origin first uses identical draws");
        const auto skipped = profile->column(edge,[&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p==start) return ColumnStructures{};
            return {};
        }).value();
        require(skipped.carts.empty(),"an older empty neighbour cannot send new traffic");
        const auto a = profile->column({-13,-5},missing).value();
        const auto b = profile->column({-13,-4},missing).value();
        require(a.objects.size()+b.objects.size()==1 && a.carts.empty() && b.carts.empty(),
                "straddling spider passage emits one cage and no phantom cart");

        circuit::runtime::EngineOptions options;
        options.data = mine_loot();
        options.flat_layers = layers;
        options.structure_programs[0] = profile;
        WorldDump state;
        state.next_entity_id = 1;
        state.entity_namespace = circuit::entity::Uuid{101,59};
        auto strict = circuit::runtime::strict_engine_factory()(bundle,0,options,&state);
        auto reference = circuit::oracle::oracle_engine_factory()(bundle,0,options,&state);
        Admissions admit;
        const auto input = admit({AddTicket{1,edge,0,TicketType::unknown,33}});
        strict->advance(input);
        reference->advance(input);
        state = strict->dump();
        require(state==reference->dump() && strict->trace()==reference->trace(), "first entry agrees");
        const auto& vehicles = state.overworld().entities;
        require(vehicles.size()==1 && vehicles.front().kind==EntityKind::minecart &&
                vehicles.front().minecart().load->loot.seed==seed && block_of(vehicles.front().position)==cell,
                "one runtime entity, sealed on creation");

        FlatColumns policy;
        policy.layers = layers;
        policy.structures = profile;
        PosixFilesystem fs;
        std::set<std::string> damaged;
        const StructureLoader load = [&](const Checkpoint&) { return profile; };
        for (bool removed : {false,true}) {
            Checkpoint snapshot{std::string(bundle.id),std::string(portal_rules),0,{},{}};
            snapshot.state = state;
            if (removed) snapshot.state.level(primary).entities.clear();
            const auto image = codec::stage_columns(fs,directory.root,42,snapshot,{},nullptr,damaged,policy).value();
            require(image.columns.empty(),"unmodified stone and mine geometry stay compact");
            codec::ColumnIndex files;
            bool unsupported{};
            auto read = codec::load_columns(fs,directory.root,42,image.bytes,55,files,unsupported,damaged,{},load);
            require(read && *read==snapshot && !unsupported && files.empty(),
                    "compact terrain does not recreate an absent cart");
        }
    }
}

CIRCUIT_TEST("flat strongholds keep the ring, portal room, unopened loot and stable device order") {
    using namespace circuit::gameplay;
    constexpr ChunkPos start{-19,-108};
    constexpr BlockPos box{-298,28,-1699}, cage{-355,15,-1723};
    const auto unknown = [](ChunkPos) -> std::optional<ColumnStructures> { return {}; };
    const auto unseen = [](ChunkPos) -> const ColumnStructures* { return nullptr; };
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack, directory;
        pack.files["data/minecraft/worldgen/structure/stronghold.json"] = R"({
            "type":"minecraft:stronghold","biomes":["minecraft:plains"],
            "step":"surface_structures","spawn_overrides":{},"terrain_adaptation":"bury"})";
        pack.files["data/minecraft/worldgen/structure_set/strongholds.json"] = R"({
            "structures":[{"structure":"minecraft:stronghold","weight":1}],
            "placement":{"type":"minecraft:concentric_rings","count":128,"distance":32,
                         "spread":3,"salt":0,"preferred_biomes":["minecraft:plains"]}})";
        pack.save();
        const std::vector<std::string> sets{"minecraft:strongholds"};
        const auto data = jigsaw::load(bundle,pack);
        for (const int height : {4,128}) {
            const FlatLayers layers{{"minecraft:stone",height}};
            const auto profile = server::flat_structure_program(bundle,0,data,jigsaw::plain,height-64,sets,layers).value();
            const auto target = profile->eye_site({0,-60,0},unseen);
            require(target && target->x==-304 && target->z==-1728,"nearest ring site at seed zero");
            const auto init = profile->initial(start).value();
            const auto& rooms = init.structures().start("minecraft:stronghold")->pieces;
            require(rooms.size()==227 && rooms[0].box==StructureBox{{-302,26,-1726},{-298,36,-1722}} &&
                    rooms[17].id=="minecraft:shpr" && rooms[17].fortress_device()==cage,"flat vertical offset");
            const auto room = profile->column(chunk_of(cage),unknown).value();
            require(room.objects.at(cage).mob == SpawnerMob::silverfish,"portal room cage");
            if (height==4) {
                circuit::runtime::EngineOptions options;
                options.flat_layers = layers;
                options.structure_programs[0] = profile;
                WorldDump seed;
                seed.next_entity_id = 1;
                seed.entity_namespace = circuit::entity::Uuid{94,52};
                auto strict = circuit::runtime::strict_engine_factory()(bundle,0,options,&seed);
                auto reference = circuit::oracle::oracle_engine_factory()(bundle,0,options,&seed);
                Admissions admit;
                const auto step = [&](std::vector<CommandBody> input) {
                    const auto tick = admit(std::move(input));
                    strict->advance(tick);
                    reference->advance(tick);
                    require(strict->dump()==reference->dump() && strict->trace()==reference->trace(),
                            "matching structure devices and targeting");
                    return strict->dump();
                };
                constexpr PlayerKey alice{1,3};
                step({ticket(1,{},0),SetGameRule{"doMobSpawning",0},SetGameRule{"randomTickSpeed",0},
                      PlayerPresence{alice,{.5,-60.,.5}},PlayerMode{alice,0},SetPlayerSlot{alice,36,{items::ender_eye,2}}});
                auto active = step({PlayerUseItem{alice,36,{.5,-58.38,.5},0,0,4.5,true,{},true}});
                require(active.overworld().entities.size()==1 && active.players.front().slots[36].count==1,
                        "the held eye launches in survival");
                if (!active.overworld().entities.front().tick_count) active = step({});
                const auto& eye = active.overworld().entities.front();
                const auto expected = bundle.protocol==769 ? Vec3{-.005204729637595138,.014999999664723873,-.029545063706134377} :
                                                             Vec3{-.005204783909335946,.015,-.02954505414544231};
                require(eye.kind==EntityKind::eye_of_ender && eye.eye().guided && eye.tick_count==1 &&
                        std::abs(eye.velocity.x-expected.x)<1e-9 && std::abs(eye.velocity.z-expected.z)<1e-9 &&
                        std::abs(eye.velocity.y-expected.y)<1e-12,"first observed homing adjustment");
                const auto entered = step({AddTicket{2,chunk_of(cage),0,TicketType::unknown,33}});
                const auto& objects = entered.overworld().block_entities;
                require(std::ranges::any_of(objects,[&](const auto& entry) {
                    return entry.first==cage && entry.second.spawner &&
                           entry.second.spawner->mob==SpawnerMob::silverfish;
                }),"the server installs a distant portal device");
            }
            const auto owner = chunk_of(box);
            auto birth = profile->column(owner,unknown).value();
            const auto& prize = birth.objects.at(box);
            require(prize.table=="minecraft:chests/stronghold_library" &&
                    prize.seed==(height==4 ? -3029470459974703540LL : 6883184951370747345LL),
                    "surface-dependent loot draws");
            Checkpoint snapshot{std::string(bundle.id),std::string(portal_rules),0,{},{}};
            snapshot.state.entity_namespace = circuit::entity::Uuid{640,20};
            snapshot.state.next_entity_id = 1;
            auto& level = snapshot.state.level(primary);
            level.pending_structures = birth.origins;
            level.chunks.push_back({.pos=owner,.generation=1,.structures=birth.index});
            std::map<BlockPos,std::uint32_t> cells;
            const auto p = chunk_origin(owner);
            for (int dx=0;dx<16;++dx) for (int dz=0;dz<16;++dz) for (int y=0;y<height;++y)
                cells[{p.x+dx,y-64,p.z+dz}] = blocks::stone().raw();
            for (const auto& [pos,edit] : birth.writes) {
                if (edit.is_air()) cells.erase(pos);
                else cells[pos] = edit.raw();
            }
            level.blocks.assign(cells.begin(),cells.end());
            level.next_block_entity_order = 81;
            for (const auto& [pos,device] : birth.objects) {
                auto object = device.initial();
                object.order = level.next_block_entity_order++;
                level.block_entities.emplace_back(pos,std::move(object));
            }
            PosixFilesystem fs;
            FlatColumns policy;
            policy.layers = layers;
            policy.structures = profile;
            const auto dir = directory.root;
            std::set<std::string> damaged;
            const auto save = [&](const Checkpoint& c) {
                return codec::stage_columns(fs,dir,42,c,{},nullptr,damaged,policy).value();
            };
            const auto image = save(snapshot);
            require(image.bytes.at(7)==std::byte{20} && image.columns.empty(),"structure object order only");
            codec::ColumnIndex files;
            bool unsupported{};
            const StructureLoader load = [&](const Checkpoint&) { return profile; };
            auto read = codec::load_columns(fs,dir,42,image.bytes,55,files,unsupported,damaged,{},load);
            require(read && *read==snapshot && !unsupported && files.empty(),"no extra block entity on reconstruction");
            auto changed = snapshot;
            auto& chest = changed.state.level(primary).block_entities.front().second;
            chest.loot = {};
            chest.slots.at(0) = {items::apple,1};
            require(save(changed).columns.size()==1,"opened inventory must be stored");
            birth.objects.erase(box);
            require(!birth.accepts(bundle,primary,owner),"missing initial loot");
        }
    }
}

CIRCUIT_TEST("compact structures bind the complete external source, both sides of a seam and a resident") {
    for (const auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack, directory;
        jigsaw::linked(pack, bundle);
        const auto select = [&] {
            return server::flat_structure_program(bundle, jigsaw::seed, jigsaw::load(bundle, pack),
                                                  jigsaw::plain, 64, jigsaw::sets).value();
        };
        const auto chosen = select();
        const auto snapshot = pristine(bundle, *chosen);
        FlatColumns policy;
        policy.layers = jigsaw::layers;
        policy.structures = chosen;
        PosixFilesystem fs;
        const auto dir = directory.root / "history";
        {
            WorldDirectory world(fs, dir, id, snapshot.rules_id, snapshot.state.entity_namespace);
            world.checkpoint_columns(snapshot, nullptr, policy).value();
        }
        const StructureLoader load = [&](const Checkpoint&) { return chosen; };
        {
            WorldDirectory world(fs, dir, id, snapshot.rules_id, snapshot.state.entity_namespace);
            require(!world.recover(), "an omitted structure needs its original recipe");
        }
        {
            WorldDirectory world(fs, dir, id, snapshot.rules_id, snapshot.state.entity_namespace);
            require(world.recover({}, 0, load).value().value().checkpoint == snapshot,
                    "directory restart restores the exact stage, final writes, residents, and empty End column");
        }
        std::set<std::string> damaged;
        const auto save = [&](const Checkpoint& c) {
            return codec::stage_columns(fs, directory.root, 42, c, {}, nullptr, damaged, policy).value();
        };
        const auto image = save(snapshot);
        require(image.bytes.at(7) == std::byte{19} && image.columns.empty(), "no external structure payloads");
        const auto read = [&](const auto& data, const StructureLoader& loader, bool expected) {
            codec::ColumnIndex columns;
            bool unsupported{};
            auto restored = codec::load_columns(fs, directory.root, 42, data, 55, columns, unsupported,
                                                damaged, {}, loader);
            require(restored.has_value() == expected && unsupported != expected && damaged.empty(),
                    "a missing or changed source never permits an older-generation fallback");
            return restored;
        };
        require(read(image.bytes, load, true).value() == snapshot, "all markers round trip");
        read(image.bytes, {}, false);
        protocol::Reader r(image.bytes);
        r.raw(16).value();
        const auto n = r.length(image.bytes.size()).value();
        r.raw(n).value();
        require(r.u8() == 14 && r.string(64)->size() == 64, "resident wrapper inside the structure extension");
        const auto records = r.length(2048, 74).value();
        require(records >= 2, "at least one complete column and one pending origin");
        for (std::size_t i = 0; i < records; ++i) {
            r.raw(9).value();
            r.string(64).value();
            auto broken = image.bytes;
            auto& last = broken.at(broken.size() - r.remaining() - 1);
            last = last == std::byte{'0'} ? std::byte{'1'} : std::byte{'0'};
            read(broken, load, false);
        }
        require(r.u8() == 12, "empty secondary columns remain independent");
        pack.files[jigsaw::frame] += " ";
        pack.save();
        auto different = select();
        read(image.bytes, [&](const Checkpoint&) { return different; }, false);
        for (const int change : {0,1,2,3,4}) {
            auto copy = snapshot;
            auto& level = copy.state.level(primary);
            if (change == 0) level.blocks.erase(level.blocks.begin());
            if (change == 1) {
                const auto at = std::ranges::find_if(level.blocks, [](auto& v) { return v.first == BlockPos{30,67,24}; });
                require(at != level.blocks.end(), "marker above the original surface");
                at->second = circuit::gameplay::blocks::glass().raw();
            }
            if (change == 2) {
                protocol::Reader raw(level.chunks.front().structures.bytes());
                auto root = protocol::nbt::read_network(raw).value();
                auto& refs = root.set("References", *root.find("References"));
                refs.set("lab:frame", protocol::nbt::Tag::long_array({}));
                level.chunks.front().structures =
                    ColumnStructures::read(bundle, primary, column, structure_fixture::bytes(root)).value();
            }
            if (change == 3) require(level.pending_structures.erase(source) == 1, "unresolved start");
            if (change == 4) {
                using protocol::nbt::Tag;
                using protocol::nbt::TagType;
                auto& saved = level.pending_structures.at(source);
                protocol::Reader raw(saved.bytes());
                auto root = protocol::nbt::read_network(raw).value();
                auto& index = root.set("structures", *root.find("structures"));
                auto& starts = index.set("starts", *index.find("starts"));
                for (const auto& key : starts.keys()) {
                    auto& start = starts.set(key, *starts.find(key));
                    auto replaced = Tag::list(TagType::compound);
                    for (auto child : start.find("Children")->items()) {
                        child.set("id", Tag::string("lab:changed"));
                        replaced.push(std::move(child));
                    }
                    start.set("Children", std::move(replaced));
                }
                saved = PendingStructureColumn::read(bundle, primary, source, structure_fixture::bytes(root)).value();
            }
            const auto changed = save(copy);
            require(changed.columns.contains({primary, column}) && read(changed.bytes, {}, true).value() == copy,
                    "modified cells, links and ambiguous starts retain the full column");
        }
        auto partial = snapshot;
        auto& stage = partial.state.level(primary).pending_structures.at(source);
        protocol::Reader old(stage.bytes());
        auto root = protocol::nbt::read_network(old).value();
        root.set("LastUpdate", protocol::nbt::Tag::long_(47));
        stage = PendingStructureColumn::read(bundle, primary, source, structure_fixture::bytes(root)).value();
        require(read(save(partial).bytes, load, true).value() == partial, "a foreign stage timestamp is retained");
    }
}
} // namespace
