// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../storage/memory_fs.hpp"
#include "../support/scenario.hpp"
#include "../support/ruin_pack.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/storage/columns.hpp"
#include <circuit/runtime/strict.hpp>

namespace circuit::test {
namespace {
namespace reef = ruin_sample;
using ship_sample::empty;
constexpr auto level = DimensionId::overworld;

// The placeable terrain may be recoverable without a block payload.
// An active index and an already created resident must remain durable.
storage::Checkpoint recover(const storage::Checkpoint& checkpoint, Terrain::Handle terrain) {
    using namespace storage::detail;
    MemoryFilesystem fs;
    const Path root = "/ruin";
    std::set<std::string> damaged;
    storage::FlatColumns policy;
    policy.terrain = terrain;
    const auto stored = stage_columns(fs, root, 1, checkpoint, {}, nullptr, damaged, policy).value();
    bool unsupported{};
    ColumnIndex out;
    auto restored = load_columns(fs, root, 1, stored.bytes, saving_format(checkpoint).value().base,
        out, unsupported, damaged, [&](const storage::Checkpoint&) { return terrain; }).value();
    require(!unsupported && damaged.empty() && out == stored.columns && checkpoint == restored &&
            storage::encode_checkpoint(checkpoint) == storage::encode_checkpoint(restored),
            "column omission preserves pending heights, identities, block entities and tickets");
    return restored;
}

CIRCUIT_TEST("ocean ruin cluster pieces survive owner-first and neighbour-first checkpoints without a second resident") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        // A world can only hold a sealed chest whose table it knows.
        const auto content = server::load_server_data(bundle, {jar, {}}).value();
        DensityPack pack;
        reef::write(pack, bundle, true);
        std::optional<ColumnStructures> canonical;
        for (bool reverse : {true,false}) {
            runtime::EngineOptions options;
            options.data = content.game;
            options.terrain = Terrain::cache_columns(ship_sample::make(pack,bundle).value());
            options.structure_programs[0] = options.terrain->structures();
            WorldDump initial;
            initial.next_entity_id = 1;
            initial.entity_namespace = entity::Uuid{276, 995};
            auto strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &initial);
            auto reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &initial);
            Admissions admit;
            const auto step = [&](std::vector<CommandBody> commands) {
                const auto batch = admit(std::move(commands));
                strict->advance(batch);
                reference->advance(batch);
                require(strict->dump() == reference->dump() && strict->trace() == reference->trace() &&
                    strict->persistence() == reference->persistence(), "one resident and one surface per marker");
            };
            const auto visit = [&](unsigned target, ChunkPos pos) {
                step({AddTicket{target,pos,0,TicketType::unknown,33}});
            };
            const auto reopen = [&] {
                options.terrain = Terrain::cache_columns(ship_sample::make(pack,bundle).value());
                options.structure_programs[0] = options.terrain->structures();
                const auto stored = recover({id,std::string(portal_rules),jigsaw::seed,strict->dump(),{}}, options.terrain);
                strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &stored.state);
                reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &stored.state);
            };
            visit(1, reverse ? reef::east : reef::owner);
            const auto initial_actors = strict->dump().overworld().entities;
            require(initial_actors.size() == 1 && initial_actors.front().kind == EntityKind::drowned &&
                    strict->dump().overworld().pending_structures.contains(reef::owner) == reverse,
                    "no extra owner ticket");
            step({RemoveTicket{1}});
            reopen();
            visit(2, reef::outer);
            reopen();
            visit(3, reverse ? reef::owner : reef::east);
            visit(4, reef::left);
            visit(5, reverse ? reef::east : reef::owner);
            const auto final_state = strict->dump();
            const auto& live = final_state.overworld();
            const auto index = strict->structure_origins(level).at(reef::owner);
            const auto phases = reef::levels(index);
            require(!live.pending_structures.contains(reef::owner) && phases.size() == 18 &&
                    phases[0] == 48 && phases[3] == 48 && phases[8] == 48 &&
                    phases[9] == 90 && phases[12] == 90 && phases[15] == 48,
                    "partial secondary layers survive a later owner and a second neighbour");
            require(live.entities.size() == 4 &&
                    std::ranges::count(live.entities, initial_actors.front().uuid, &Entity::uuid) == 1,
                    "reopening the original column never recreates its drowned");
            if (canonical) require(index == *canonical, "identical settled sections, independent of visit order");
            canonical = index;
        }
    }
}

CIRCUIT_TEST("ocean ruin phase updates reject crossing another layer and preserve a pending neighbour on budget failure") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        reef::write(pack,bundle,true);
        const auto field = ship_sample::make(pack,bundle).value();
        const auto pass = field->structures();
        const auto before = pass->initial(reef::owner).value();
        const auto known = [&](ChunkPos p) -> std::optional<ColumnStructures> {
            if (p == reef::owner) return before.structures();
            return {};
        };
        const auto work = [&](ChunkPos p) { return p == reef::owner ? &before : nullptr; };
        const auto raw = pass->column(reef::east,known).value();
        auto plan = raw;
        std::size_t budget = before.structures().bytes().size() - 1;
        require(!plan.prepare(bundle,level,reef::east,known,work,budget), "bind before mutation");
        plan = raw;
        budget = 16u << 20;
        plan.adjustments.at(reef::owner).ruins.at("lab:frame")[0] = 48;
        require(!plan.prepare(bundle,level,reef::east,known,work,budget), "different site outside target");
        plan = raw;
        require(plan.prepare(bundle,level,reef::east,known,work,budget), "valid pending settlement");
        const auto& after = plan.adjustments.at(reef::owner).pending;
        require(after.with_index(bundle,before.structures()).value() == before && after.bytes().size() == before.bytes().size(),
                "the original pending payload is otherwise unchanged");
        const auto continued = ship_sample::resume(*pass, reef::owner, after).value();
        auto phases = reef::levels(continued.index);
        require(phases[0] == 48 && phases[5] == 48 && phases[6] == 90,
                "the arriving owner cannot restore markers in the earlier neighbour");
    }
}
} // namespace
} // namespace circuit::test
