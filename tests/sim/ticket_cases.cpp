// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/runtime/ticket_levels.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
constexpr auto surface = DimensionId::overworld;
constexpr auto nether = DimensionId::the_nether;
constexpr auto end = DimensionId::the_end;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

struct Replay {
    const VersionBundle& bundle;
    std::unique_ptr<circuit::runtime::Engine> strict, oracle;
    std::uint64_t admission{};

    explicit Replay(const VersionBundle& b) : bundle(b) { open(nullptr); }
    void open(const WorldDump* state) {
        strict = circuit::runtime::strict_engine_factory()(bundle, 13, {}, state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 13, {}, state);
        require(strict->dump() == oracle->dump(), "restored ticket state");
    }

    WorldDump step(std::vector<std::pair<DimensionId, CommandBody>> inputs = {}) {
        std::vector<Command> batch;
        for (auto& [dimension, body] : inputs) batch.push_back({++admission, std::move(body), dimension});
        strict->advance(batch);
        oracle->advance(batch);
        const auto got = strict->dump();
        require(got == oracle->dump(), "ticket state and both chunk levels");
        require(strict->trace() == oracle->trace(), "ticket phase and coordinate order");
        require(strict->changes() == oracle->changes() && strict->events() == oracle->events() &&
                strict->persistence() == oracle->persistence(), "ticket effects on all projections");
        return got;
    }
};

ChunkLevels at(const WorldDump& state, DimensionId id, ChunkPos pos) {
    for (const auto& c : state.level(id).chunks)
        if (c.pos == pos) return {c.load, c.simulation};
    return {};
}

CIRCUIT_TEST("ticket updates remove only the old dimension's share of overlapping squares") {
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_simulation(version));
        run.step({{surface, ticket(1, {0, 0}, 0)}, {surface, ticket(2, {2, 0}, 0)},
                  {surface, ticket(3, {-15, 0}, 0)}, {nether, ticket(4, {0, 0}, 0)}});
        auto after = run.step({{end, RemoveTicket{1}}});
        require(at(after, surface, {0, 0}) == ChunkLevels{33, 33} &&
                at(after, nether, {0, 0}) == ChunkLevels{31, 31}, "minimum from the remaining ticket");
        require(of_kind(run.strict->trace(), TraceKind::chunk_unloaded).size() == 10 &&
                of_kind(run.strict->trace(), TraceKind::chunk_level_changed).size() == 3,
                "ten departures and three downgrades");
        after = run.step({{surface, RemoveTicket{4}}, {end, ticket(4, {-2, 0}, 0)},
                          {nether, ticket(4, {8, 9}, 0)}, {end, RemoveTicket{99}}});
        require(of_kind(run.strict->trace(), TraceKind::command_rejected).size() == 2, "invalid changes rejected");
        require(at(after, nether, {0, 0}) == ChunkLevels{} &&
                at(after, end, {-2, 0}) == ChunkLevels{31, 31}, "id reused in another dimension");
        run.step({{end, RemoveTicket{4}}, {end, ticket(4, {-2, 0}, 0)},
                  {nether, ticket(5, {2, 0}, 0)}, {surface, RemoveTicket{5}}});
        require(of_kind(run.strict->trace(), TraceKind::chunk_loaded).empty() &&
                of_kind(run.strict->trace(), TraceKind::chunk_unloaded).empty(), "transient tickets have no lifetime");
    }
}

CIRCUIT_TEST("restored force marks remain dimension-local when the spawn ticket is removed") {
    constexpr ChunkPos home{-1, -1}, edge{2, -1};
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_simulation(version));
        const auto saved = run.step({{surface, AddTicket{1, home, 0, TicketType::start, 30}},
                                     {surface, ticket(2, home, 0)}, {nether, ticket(3, home, 0)},
                                     {end, ticket(4, home, 0)}});
        require(at(saved, surface, home) == ChunkLevels{30, 30} && at(saved, surface, edge) == ChunkLevels{33, 33},
                "radius two covers the mark and adds an outer ring");
        run.open(&saved);
        const auto after = run.step({{surface, RemoveTicket{1}}, {nether, RemoveTicket{3}}});
        require(at(after, surface, home) == ChunkLevels{31, 31} && at(after, surface, edge) == ChunkLevels{},
                "the Overworld mark alone remains at spawn");
        require(at(after, nether, home) == ChunkLevels{} && at(after, end, home) == ChunkLevels{31, 31},
                "clearing the Nether leaves the End alone");
    }
}

CIRCUIT_TEST("ticket updates combine simulation and loading across expiry and restore") {
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_simulation(version));
        const AddTicket simulate{1, {-2, 0}, 1, TicketType::player_simulation, 29, 5};
        const AddTicket load{2, {-1, 0}, 0, TicketType::player_loading, 31, 0};
        const AddTicket weak{3, {-1, 0}, 0, TicketType::player_simulation, 32, 0};
        const auto first = run.step({{surface, simulate}, {surface, weak}});
        require(first.overworld().chunks.empty(), "simulation alone cannot materialize a column");
        const auto loaded = run.step({{surface, load}, {surface, PlayerPresence{{5, 6}, {-7.5, 3, 2}}}});
        require(at(loaded, surface, {-1, 0}) == ChunkLevels{31, 31} &&
                at(loaded, surface, {1, 0}) == ChunkLevels{33, 33}, "load clamps stronger simulation");
        const auto saved = run.step();
        run.open(&saved);
        run.step();
        run.step();
        const auto expired = run.step();
        require(at(expired, surface, {-1, 0}) == ChunkLevels{31, 32} &&
                at(expired, surface, {1, 0}) == ChunkLevels{33, 34}, "expiry reveals weaker simulation");
        require(of_kind(run.strict->trace(), TraceKind::chunk_level_changed).empty(),
                "simulation alone cannot change load status");
        run.step({{end, RemoveTicket{3}}});
        const auto again = run.step({{surface, simulate}});
        require(at(again, surface, {-1, 0}) == ChunkLevels{31, 31}, "simulation resumes without a reload");
    }
}

CIRCUIT_TEST("ticket updates reconcile restored columns and compose moves with simultaneous expiry") {
    for (auto version : versions) {
        Replay run(**BundleRegistry::select_for_simulation(version));
        const AddTicket left{7, {-6, 0}, 0, TicketType::post_teleport, 32, 2};
        auto saved = run.step({{surface, left}, {surface, ticket(8, {4, 0}, 0)}});
        // An import can supply the previous columns with different ticket coverage.
        auto it = std::ranges::find(saved.tickets, 8u, &Ticket::id);
        require(it != saved.tickets.end(), "ticket in checkpoint");
        it->center = {7, 0};
        run.open(&saved);
        auto state = run.step();
        require(at(state, surface, {2, 0}) == ChunkLevels{} &&
                at(state, surface, {7, 0}) == ChunkLevels{31, 31}, "initial reconciliation includes old and new coverage");
        state = run.step({{nether, RemoveTicket{8}}, {surface, ticket(8, {-4, 0}, 0)}});
        require(at(state, surface, {-6, 0}) == ChunkLevels{33, 33} &&
                at(state, surface, {7, 0}) == ChunkLevels{}, "no intermediate unload at overlapping expiry");
        run.step();
    }
}

using circuit::runtime::detail::ColumnLevels;
using circuit::runtime::detail::affected_levels;

CIRCUIT_TEST("ticket updates visit the changed footprint without expanding its neighbors") {
    const std::vector<Ticket> old{
        {1, {0, 0}, 0}, {2, {2, 0}, 0}, {3, {-15, 0}, 0}, {4, {0, 0}, 0, TicketType::forced, 31, 0, nether}};
    auto next = old;
    next.erase(next.begin());
    next[1].expires = 32;
    const auto affected = affected_levels(surface, old, next);
    require(affected.size() == 25 && affected_levels(nether, old, next).empty(), "only the removed square");
    unsigned absent = 0;
    for (auto [pos, levels] : affected) {
        require(chebyshev_distance(pos, {}) <= 2, "no expanded neighbor or renewal");
        if (levels == ChunkLevels{}) ++absent;
    }
    require(absent == 10 && affected.at({0, 0}) == ChunkLevels{33, 33}, "overlap keeps its second minimum");
    require(affected_levels(surface, next, next).empty(), "stable tickets leave no work");
    next[0].center = {6, 0};
    const auto moved = affected_levels(surface, old, next);
    require(moved.size() == 55 && moved.at({8, 2}) == ChunkLevels{33, 33}, "three squares coalesced by position");
}

CIRCUIT_TEST("ticket updates agree with full recomputation across radii and independent level minima") {
    for (auto version : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(version);
        TicketSet tickets;
        ColumnLevels live;
        std::vector<Ticket> prior;
        for (unsigned i = 0; i < 90; ++i) {
            const auto id = i % 7;
            if (i >= 7) require(tickets.remove(id).has_value(), "replace existing ticket");
            const auto type = static_cast<TicketType>(i % ticket_type_count);
            const auto level = static_cast<std::uint8_t>(i % 2 ? 28 + i % 17 : i % 45);
            const auto radius = static_cast<std::uint8_t>(std::min(i % 5, 1u + level));
            const ChunkPos center{static_cast<int>(i % 11) - 5, static_cast<int>(i * 7 % 13) - 6};
            require(tickets.add({id, center, radius, type, level, 0}, surface, i, b.limits).has_value(), "valid ticket");
            auto next = tickets.list();
            for (auto [pos, target] : affected_levels(surface, prior, next)) {
                if (target.load == unloaded_level) live.erase(pos);
                else live[pos] = target;
            }
            const auto full = tickets.levels(surface);
            require(live.size() == full.size(), "same loaded set size");
            for (auto [key, levels] : full)
                require(live.at(key.pos) == levels, "same load and simulation minima");
            prior = std::move(next);
        }
    }
}
} // namespace
