// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../support/structure_fixture.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../../src/storage/columns.hpp"
#include "memory_fs.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/runtime/structures.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
using namespace circuit::storage;
namespace fixture = circuit::test::structure_fixture;
namespace runtime = circuit::runtime;
constexpr auto dim = DimensionId::overworld;
constexpr ChunkPos source{-1, -1}, adjacent{0, -1};
constexpr circuit::entity::Uuid space{28, 171};

CIRCUIT_TEST("structure records bind the source column, release, dimension and signed reference words") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        auto read = [&](ChunkPos c, auto tag) { return ColumnStructures::read(bundle, dim, c, fixture::bytes(tag)); };
        const auto origin = fixture::index(source, true, {source});
        const auto data = read(source, origin).value();
        require(data.start("lab:bridge")->references == 1 &&
                !data.start("lab:empty")->valid() && data.start("lab:bridge")->contains({6, 22, -2}) &&
                !data.start("lab:bridge")->contains({0, 25, -5}) &&
                std::ranges::equal(data.bytes(), fixture::bytes(origin)), "piece bounds, gaps and opaque extras");
        require(!read(adjacent, origin) && !data.accepts(bundle.protocol, DimensionId::the_end, source) &&
                !data.accepts(bundle.protocol == 769 ? 772 : 769, dim, source), "source identity");
        auto edge = read(adjacent, fixture::index(adjacent, false, {{-8, -9}})).value();
        require(edge.references().front().origins.front() == ChunkPos{-8, -9} &&
                !read(adjacent, fixture::index(adjacent, false, {{-9, -9}})) &&
                !read(adjacent, fixture::index(adjacent, false, {source, source})) &&
                !read(adjacent, fixture::index(adjacent, false, {{INT32_MIN, INT32_MAX}})),
                "negative coordinates, radius, duplicates and subtraction without overflow");
        auto raw = fixture::bytes(origin);
        raw.push_back(std::byte{});
        require(!ColumnStructures::read(bundle, dim, source, raw), "trailing bytes");
        auto partial = fixture::unfinished(bundle, source);
        partial.set("Status", fixture::Tag::string("minecraft:full"));
        require(!PendingStructureColumn::read(bundle, dim, source, fixture::bytes(partial)), "full columns use the typed path");
    }
}

CIRCUIT_TEST("marker 171 saves a full reference and an unfinished source without loading either chunk") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        Checkpoint c{id, std::string(portal_rules), 17, {}, {}};
        c.state.entity_namespace = space;
        c.state.next_entity_id = 1;
        auto& level = c.state.level(dim);
        level.chunks.push_back({.pos = adjacent, .generation = 1});
        const auto legacy = encode_checkpoint(c);
        const auto before = digest(c.state);
        auto& col = level.chunks.front();
        col.structures = ColumnStructures::read(bundle, dim, adjacent,
                                                fixture::bytes(fixture::index(adjacent, false, {source}))).value();
        auto column = circuit::storage::detail::encode_column(level, 55);
        require(circuit::storage::detail::decode_column(column, {dim, adjacent}, 55) == level &&
                !circuit::storage::detail::decode_column(column, {dim, source}, 55), "detached structure column");
        const auto proto = fixture::bytes(fixture::unfinished(bundle, source));
        level.pending_structures[source] = PendingStructureColumn::read(bundle, dim, source, proto).value();
        const auto both = encode_checkpoint(c);
        require(both.at(11) == std::byte{171} && decode_checkpoint(both) == c &&
                digest(c.state) != before, "starts and references survive a complete checkpoint");
        MemoryFilesystem fs;
        const Path path = "/structures";
        {
            WorldDirectory writer(fs, path, id, c.rules_id, space);
            writer.checkpoint_columns(c).value();
        }
        WorldDirectory reader(fs, path, id, c.rules_id, space);
        require(reader.recover().value().value().checkpoint == c, "source and referring column live in separate records");
        for (auto factory : {runtime::strict_engine_factory(), runtime::server_engine_factory(),
                             circuit::oracle::oracle_engine_factory()}) {
            auto engine = factory(bundle, 17, {}, &c.state);
            const auto& starts = engine->structure_origins(dim);
            require(starts.size() == 1 && starts.contains(source) &&
                    starts.at(source).start("lab:bridge") && engine->structure_origins(DimensionId::the_end).empty(),
                    "the directory contains the unfinished start, not the referring column");
            auto hit = runtime::structures_at(*engine, dim, {5, 31, -6});
            auto miss = runtime::structures_at(*engine, dim, {5, 26, -6});
            require(hit && hit->present == std::vector<std::string>{"lab:bridge"} &&
                    miss && miss->present.empty() && miss->unresolved.empty() &&
                    !engine->column({dim, adjacent}) && !engine->column({dim, source}) &&
                    !runtime::structures_at(*engine, DimensionId::the_end, {5, 31, -6}),
                    "lookup uses the source pieces without a new ticket");
            require(engine->dump().overworld().pending_structures == level.pending_structures,
                    "no exposure as a completed chunk");
        }
        auto saved_structure = col.structures;
        col.structures = {};
        col.pos = source;
        require(!circuit::storage::detail::saving_format(c), "pending and full positions cannot overlap");
        col.pos = adjacent;
        col.structures = saved_structure;
        c.rules_id = player_rules;
        require(!circuit::storage::detail::saving_format(c), "old rules cannot drop the structure record");
        c.rules_id = portal_rules;
        level.pending_structures.clear();
        auto engine = runtime::server_engine_factory()(bundle, 17, {}, &c.state);
        const auto unknown = runtime::structures_at(*engine, dim, {5, 31, -6});
        require(unknown && unknown->unresolved == std::vector<std::string>{"lab:bridge"}, "missing source");
        col.structures = {};
        require(legacy == encode_checkpoint(c) && digest(c.state) == before, "unchanged legacy layout");
    }
}


CIRCUIT_TEST("marker 179 keeps the End fight outside the lifetime of its central column") {
    using circuit::gameplay::EndFight;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Checkpoint c{id, std::string(portal_rules), 17, {}, {}};
        c.state.entity_namespace = space;
        c.state.next_entity_id = 1;
        auto& level = c.state.level(dim);
        level.chunks.push_back({.pos = adjacent, .generation = 1});
        const auto legacy = encode_checkpoint(c);
        const auto before = digest(c.state);
        const auto column = circuit::storage::detail::encode_column(level, 55);
        auto& fight = c.state.end_fight.emplace(EndFight::initial(0));
        require(fight.gateways == std::vector<std::uint8_t>{6,1,15,17,4,18,12,11,14,7,19,3,16,9,8,10,2,13,5,0},
                "seed zero gateway draw order before first kill");
        fight.needs_scan = false;
        fight.killed = fight.previously_killed = true;
        fight.gateways.pop_back();
        fight.dragon = circuit::entity::Uuid{12, 13};
        fight.portal = BlockPos{0, 62, 0};
        fight.offerings = {{{1, 2}, {3, 4}, {5, 6}, {7, 8}}};
        fight.ritual_tick = 603;
        fight.audience_clock = 19;
        fight.crystal_clock = 99;
        fight.crystals = 8;
        const auto bytes = encode_checkpoint(c);
        require(bytes.at(11) == std::byte{179} && decode_checkpoint(bytes) == c &&
                before != digest(c.state) && circuit::storage::detail::encode_column(level, 55) == column,
                "one tick before completion, state is global");
        fight.ritual_tick = 604;
        require(!circuit::storage::detail::saving_format(c), "no replay after the terminal tick");
        fight.ritual_tick = 0;
        std::swap(fight.offerings[1], fight.offerings[2]);
        require(fight.valid(), "identity is independent of spawn order");
        fight.offerings[2] = fight.offerings[0];
        require(!circuit::storage::detail::saving_format(c), "duplicate summoning identity");
        fight.offerings = {};
        fight.find_crystals = true;
        require(decode_checkpoint(encode_checkpoint(c)) == c, "deferred scan from an imported ritual");
        c.rules_id = player_rules;
        require(!circuit::storage::detail::saving_format(c), "cannot discard global fight in legacy rules");
        c.rules_id = portal_rules;
        c.state.end_fight.reset();
        require(legacy == encode_checkpoint(c) && digest(c.state) == before, "unchanged legacy layout");
    }
}
} // namespace
