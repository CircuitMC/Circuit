// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../storage/memory_fs.hpp"
#include "../support/scenario.hpp"
#include "../support/portal_pack.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/storage/columns.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::test {
namespace {
namespace rupo = portal_sample;

CIRCUIT_TEST("ruined portal cover crosses a bare column without introducing a spurious reference or origin") {
    for (const auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        DensityPack pack;
        rupo::write(pack,bundle,rupo::setup("on_land_surface"),{16,16,16});
        const auto field = Terrain::cache_columns(ship_sample::make(pack,bundle).value());
        const auto pass = field->structures();
        constexpr ChunkPos fringe{-1,0};
        const auto bare = pass->column(fringe,ship_sample::empty).value();
        require(!bare.index && bare.origins.empty() && bare.accepts(bundle,DimensionId::overworld,fringe),
                "no synthetic reference over painted ground");
        const auto held = pass->column({0,1},ship_sample::empty).value();
        require(held.index.references().size()==1 && held.origins.size()==1 && held.origins.contains({}),
                "the rotated template box still contributes a real reference");
        const auto start = rupo::piece(held.origins.at({}).structures());
        require(start.find("Template")->text()=="minecraft:ruined_portal/portal_2" &&
                start.find("Rotation")->text()=="COUNTERCLOCKWISE_90" &&
                start.find("Properties")->find("air_pocket")->integer()==0,
                "surface anchor recorded before emitting a clipped slice");
        int rock = 0, magma = 0, chests = 0;
        for (int z=-1; z<=1; ++z) for (int x=-1; x<=1; ++x) {
            const auto cells = field->column({x,z});
            for (int y=37; y<=47; ++y) for (int i=0; i<256; ++i) {
                const auto index = (y-field->shape().min_y)*256+i;
                const auto raw = physics::registry_state_of(field->palette()[cells.at(index)]).value();
                const auto kind = registry::game_name(registry::block_of(raw).value());
                rock += kind=="netherrack";
                magma += kind=="magma_block";
                if (x==-1 && z==0 && y==44 && i==7*16+13)
                    require(kind=="magma_block","drip in a column outside the saved box");
            }
            const auto local = field->initial_blocks({x,z},cells);
            for (const auto& [where,box] : local) {
                ++chests;
                require(where==BlockPos{2,49,14} && box.loot.seed==3853998875738340808LL,
                        "one sealed container under the centre stream");
            }
        }
        require(rock==728 && magma==49 && chests==1,"two rock passes, including interior drips");
    }
}

CIRCUIT_TEST("ruined portal columns resume in both orders through native terrain omission without rerolling loot") {
    using namespace storage::detail;
    for (const auto id : {"java-1.21.4","java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id,portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        // A world can only hold a sealed chest whose table it knows.
        const auto content = server::load_server_data(bundle, {jar, {}}).value();
        DensityPack pack;
        rupo::write(pack,bundle,rupo::setup("on_land_surface"),{16,16,16});
        std::optional<ColumnStructures> known;
        for (bool owner_first : {false,true}) {
            runtime::EngineOptions options;
            options.data = content.game;
            const auto bind = [&] {
                options.terrain = Terrain::cache_columns(ship_sample::make(pack,bundle).value());
                options.structure_programs[0] = options.terrain->structures();
            };
            bind();
            WorldDump initial;
            initial.next_entity_id = 1;
            initial.entity_namespace = entity::Uuid{276,1200};
            auto actual = runtime::strict_engine_factory()(bundle,jigsaw::seed,options,&initial);
            auto expected = oracle::oracle_engine_factory()(bundle,jigsaw::seed,options,&initial);
            Admissions admit;
            const auto visit = [&](unsigned id,ChunkPos pos) {
                const auto batch = admit({AddTicket{id,pos,0,TicketType::unknown,33}});
                actual->advance(batch);
                expected->advance(batch);
                require(actual->dump()==expected->dump() && actual->trace()==expected->trace() &&
                        actual->persistence()==expected->persistence(),"deterministic portal activation");
            };
            constexpr ChunkPos owner{}, edge{0,1};
            visit(1,{-1,0});
            require(actual->dump().overworld().pending_structures.empty(),"cover without an origin ticket");
            visit(2,owner_first ? owner : edge);
            require(actual->dump().overworld().pending_structures.contains(owner)!=owner_first,
                    "a genuine outlying reference holds the start once");
            const storage::Checkpoint before{id,std::string(portal_rules),jigsaw::seed,actual->dump(),{}};
            MemoryFilesystem fs;
            std::set<std::string> damaged;
            storage::FlatColumns policy;
            policy.terrain = options.terrain;
            const Path root = "/portal";
            const auto saved = stage_columns(fs,root,1,before,{},nullptr,damaged,policy).value();
            bind();
            bool unsupported{};
            ColumnIndex rows;
            const auto after = load_columns(fs,root,1,saved.bytes,saving_format(before).value().base,
                rows,unsupported,damaged,[&](const storage::Checkpoint&) { return options.terrain; }).value();
            require(before==after && rows==saved.columns && !unsupported && damaged.empty(),
                    "bare columns, deferred loot and real starts all retain their identity");
            actual = runtime::strict_engine_factory()(bundle,jigsaw::seed,options,&after.state);
            expected = oracle::oracle_engine_factory()(bundle,jigsaw::seed,options,&after.state);
            visit(3,owner_first ? edge : owner);
            const auto current = actual->structure_origins(DimensionId::overworld).at(owner);
            require(!actual->dump().overworld().pending_structures.contains(owner) && (!known || *known==current),
                    "an owner never inherits an altered height or duplicate origin");
            known = current;
        }
    }
}
} // namespace
} // namespace circuit::test
