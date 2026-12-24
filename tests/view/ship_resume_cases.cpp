// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/scenario.hpp"
#include "../support/ship_pack.hpp"
#include "../support/structure_fixture.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/structure_window.hpp>
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test {
namespace {
namespace ship = ship_sample;
constexpr auto overworld = DimensionId::overworld;
constexpr ChunkPos owner{}, adjacent{0,1};

CIRCUIT_TEST("shipwreck decoration moves an existing start without rewriting its neighbouring cells") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool backwards : {false,true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        // A world can only hold a sealed chest whose table it knows.
        const auto content = server::load_server_data(bundle, {jar, {}}).value();
        DensityPack pack;
        ship::populate(pack, bundle, true, -64);
        runtime::EngineOptions options;
        options.data = content.game;
        options.terrain = Terrain::cache_columns(ship::make(pack, bundle).value());
        options.structure_programs[0] = options.terrain->structures();
        WorldDump initial;
        initial.next_entity_id = 1;
        initial.entity_namespace = entity::Uuid{276, 260};
        auto strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &initial);
        auto reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &initial);
        Admissions admit;
        const auto visit = [&](std::uint32_t id, ChunkPos pos) {
            const auto batch = admit({AddTicket{id, pos, 0, TicketType::unknown, 33}});
            strict->advance(batch);
            reference->advance(batch);
            require(strict->dump() == reference->dump() && strict->persistence() == reference->persistence() &&
                    strict->trace() == reference->trace(), "strict and reference publish the same slice");
        };
        visit(1, backwards ? adjacent : owner);
        const auto first = strict->dump();
        require(first.overworld().chunks.size() == 1 &&
                first.overworld().pending_structures.contains(owner) == backwards &&
                ship::y(strict->structure_origins(overworld).at(owner)) == (backwards ? 45 : 43),
                "the first slice updates only its own blocks and the origin index");
        const storage::Checkpoint point{id, std::string(portal_rules), jigsaw::seed, first, {}};
        const auto copy = storage::decode_checkpoint(storage::encode_checkpoint(point)).value();
        require(copy.state == first, "the reference, height and sealed loot survive reconstruction");
        strict = runtime::strict_engine_factory()(bundle, jigsaw::seed, options, &copy.state);
        reference = oracle::oracle_engine_factory()(bundle, jigsaw::seed, options, &copy.state);
        visit(2, backwards ? owner : adjacent);
        const auto& live = strict->dump();
        require(!live.overworld().pending_structures.contains(owner) &&
                ship::y(strict->structure_origins(overworld).at(owner)) == (backwards ? 43 : 45),
                "the last slice owns the stored height");
        require(state_at(live, {4,45,9}) == blocks::chest(Direction::west) &&
                state_at(live, {4,47,27}) == blocks::chest(Direction::west),
                "neither load order erases or relocates the first chest");
        if (!backwards) {
            const auto changed = runtime::persistence_between(first, live);
            require(std::ranges::contains(changed.columns, ChunkKey{overworld, owner}),
                    "a changed owner index dirties the original column");
        }
    }
}

CIRCUIT_TEST("a temporary structure window preflights both orders without mutating its earlier plan") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        ship::populate(pack, bundle, true, -64);
        const auto pass = ship::make(pack, bundle).value()->structures();
        StructureWindow window;
        const std::array forward{owner, adjacent}, reverse{adjacent, owner};
        require(window.prepare(bundle, overworld, forward, pass.get(), {}, 0, ship::empty), "forward preflight");
        const auto& change = window.find(adjacent)->adjustments.at(owner);
        require(change.before == window.find(owner)->index && ship::y(change.before) == 43 &&
                ship::y(change.after) == 45 && change.pending.bytes().empty(), "checked before and after images");
        auto plan = *window.find(adjacent);
        auto none = [](ChunkPos) -> const PendingStructureColumn* { return nullptr; };
        std::size_t budget = ColumnStructures::max_bytes;
        require(!plan.prepare(bundle, overworld, adjacent, ship::empty, none, budget),
                "a missing expected start cancels the window");
        const auto known = [&](ChunkPos pos) -> std::optional<ColumnStructures> {
            if (pos == owner) return change.before;
            return {};
        };
        budget = change.before.bytes().size() - 1;
        require(!plan.prepare(bundle, overworld, adjacent, known, none, budget), "bounded metadata");
        require(window.prepare(bundle, overworld, reverse, pass.get(), {}, 0, ship::empty), "reverse preflight");
        require(ship::y(window.find(adjacent)->origins.at(owner).structures()) == 45 &&
                ship::y(window.find(owner)->index) == 43, "the pending origin is consumed by the second visit");
    }
}

CIRCUIT_TEST("shipwreck height changes preserve list tags, lookup counts, stage bytes and unrelated fields") {
    using namespace protocol::nbt;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        DensityPack pack;
        ship::populate(pack, bundle, true, -64);
        const auto pass = ship::make(pack, bundle).value()->structures();
        const auto initial = pass->initial(owner).value();
        protocol::Reader input(initial.bytes());
        auto root = read_network(input).value();
        auto structures = *root.find("structures");
        auto starts = *structures.find("starts");
        auto frame = *starts.find("lab:frame");
        frame.set("references", Tag::int_(6));
        starts.set("lab:frame", std::move(frame));
        structures.set("starts", std::move(starts));
        root.set("structures", std::move(structures));
        const auto known = PendingStructureColumn::read(bundle, overworld, owner, structure_fixture::bytes(root)).value();
        const auto move = known.structures().shift_ships(bundle, {{"lab:frame", 45}}).value();
        require(ship::y(move) == 45 && move.start("lab:frame")->references == 6 &&
                move.bytes().size() == known.structures().bytes().size(), "fixed-length integer fields only");
        const auto full = known.with_index(bundle, move).value();
        const auto access = [&](ChunkPos pos) -> std::optional<ColumnStructures> {
            if (pos == owner) return full.structures();
            return {};
        };
        auto accepted = pass->resume(owner, full, access).value();
        require(ship::y(accepted.index) == 43 && accepted.index.start("lab:frame")->references == 6,
                "resume preserves the lookup count");
        root.set("opaque", Tag::string("guard"));
        const auto opaque = PendingStructureColumn::read(bundle, overworld, owner, structure_fixture::bytes(root)).value();
        auto update = pass->column(adjacent, [&](ChunkPos pos) -> std::optional<ColumnStructures> {
            if (pos == owner) return opaque.structures();
            return {};
        }).value();
        auto budget = PendingStructureColumn::max_bytes * 2;
        require(update.prepare(bundle, overworld, adjacent,
                    [&](ChunkPos) -> std::optional<ColumnStructures> { return opaque.structures(); },
                    [&](ChunkPos) { return &opaque; }, budget), "pending change admitted");
        const auto& adjusted = update.adjustments.at(owner).pending;
        require(adjusted.with_index(bundle, opaque.structures()).value() == opaque &&
                adjusted.bytes().size() == opaque.bytes().size(), "opaque stage retained byte for byte");
        require(!pass->resume(owner, adjusted, access), "unrecognized pending work is still protected");
        const auto wrong = known.structures().shift_ships(bundle, {{"lab:frame", 122}}).value();
        require(!pass->resume(owner, known.with_index(bundle, wrong).value(), access),
                "an impossible earlier ship height cannot be overwritten");
    }
}

} // namespace
} // namespace circuit::test
