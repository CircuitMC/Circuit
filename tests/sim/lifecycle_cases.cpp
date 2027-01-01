// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <array>
#include <set>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

const WorldDump::Chunk& column(const WorldDump& d, ChunkPos pos = {}) {
    const auto& chunks = d.overworld().chunks;
    const auto at = std::ranges::find(chunks, pos, &WorldDump::Chunk::pos);
    require(at != chunks.end(), "column exists");
    return *at;
}

struct LivePair {
    const VersionBundle& bundle;
    runtime::EngineOptions options{};
    std::unique_ptr<runtime::Engine> strict, oracle, restored_strict, restored_oracle;
    Admissions admit;

    explicit LivePair(const char* version) : bundle(**BundleRegistry::select_for_simulation(version)) {
        options.chunk_lifecycle = runtime::ChunkLifecycle::live;
        strict = runtime::strict_engine_factory()(bundle, 17, options, nullptr);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 17, options, nullptr);
    }

    WorldDump step(std::vector<CommandBody> bodies, bool save = false) {
        const auto commands = admit(std::move(bodies));
        strict->advance(commands);
        auto state = strict->dump();
        for (auto* e : {oracle.get(), restored_oracle.get(), restored_strict.get()}) {
            if (!e) continue;
            e->advance(commands);
            require(e->trace() == strict->trace() && e->dump() == state, "live traces and dumps across a restore");
            require(e->changes() == strict->changes() && e->persistence() == strict->persistence(), "live publications");
        }
        if (save) {
            restored_strict = runtime::strict_engine_factory()(bundle, 17, options, &state);
            restored_oracle = circuit::oracle::oracle_engine_factory()(bundle, 17, options, &state);
        }
        return state;
    }
};

CIRCUIT_TEST("live reload preserves the delay at actual unload and freezes a temporary border") {
    const BlockPos diode{6, 1, 2};
    const SpawnItem item{{2.5, 1., 4.5}, {}, {items::stone, 1}};
    const SummonEntity primed{"minecraft:tnt", {4.5, 2., 4.5}, {}};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto check = [&](std::vector<CommandBody> entities, bool write, bool hold) {
            LivePair s(version);
            s.step({ticket(1, {}, 0), SetGameRule{"randomTickSpeed", 0}});
            append(entities, {place({6, 0, 2}, blocks::stone()), place(diode, blocks::repeater(Direction::east, 4))});
            s.step(std::move(entities));
            const auto previous = s.step({place({5, 1, 2}, blocks::redstone_block())}, true);
            require(previous.overworld().ticks.size() == 1 && previous.overworld().ticks.front().tick.due == 10, "eight-tick delay");
            std::vector<CommandBody> drop;
            if (write) drop.push_back(place({8, 1, 2}, blocks::stone()));
            drop.push_back(RemoveTicket{1});
            const auto state = s.step(std::move(drop), true);
            const auto& c = column(state);
            require(c.level == (hold ? ChunkLevel::border : ChunkLevel::unloaded) && state.tickets.empty(), "status at withdrawal");
            require(column(state, {1, 0}).level == ChunkLevel::unloaded, "no extra ring around an access");
            require(state.overworld().entities == previous.overworld().entities, "no extra entity tick");
            const auto removed = of_kind(s.strict->trace(), TraceKind::entity_removed);
            require(removed.size() == (hold ? 0 : previous.overworld().entities.size()), "immediate removal count");
            const auto unloaded = s.step({}, true);
            require(column(unloaded).level == ChunkLevel::unloaded && column(unloaded).saved_at == (hold ? 5 : 4), "save boundary");
            require(of_kind(s.strict->trace(), TraceKind::entity_removed).size() == (hold ? previous.overworld().entities.size() : 0),
                    "deferred removal count");
            s.step({});
            s.step({});
            const auto back = s.step({ticket(2, {}, 0)}, true);
            const Tick due = hold ? 13 : 14;
            require(column(back).generation == 1 && back.overworld().ticks.size() == 1 &&
                    back.overworld().ticks.front().tick.due == due, "delay counted from actual unload");
            for (Tick t = 9; t <= 14; ++t)
                require(state_at(s.step({}), diode) == blocks::repeater(Direction::east, 4, t >= due), "power on the shifted tick");
        };
        check({}, false, false);
        check({}, true, true);
        check({item}, false, true);
        check({primed}, false, false);
        check({primed}, true, false);
        check({item, primed}, false, true);
        check({primed, item}, false, false);
    }
}

CIRCUIT_TEST("live renewal during a temporary border preserves generation and entity identity") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        LivePair s(version);
        s.step({ticket(1, {}, 0)});
        const auto original = s.step({SpawnItem{{2.5, 3., 4.5}, {}, {items::stone, 1}}});
        const auto held = s.step({RemoveTicket{1}}, true);
        require(column(held).level == ChunkLevel::border && original.overworld().entities == held.overworld().entities, "held");
        const auto renewed = s.step({ticket(2, {}, 0)});
        require(column(renewed).generation == column(original).generation && renewed.overworld().entities.size() == 1 &&
                renewed.overworld().entities.front().id == original.overworld().entities.front().id &&
                renewed.overworld().entities.front().last_tick == 4 && of_kind(s.strict->trace(), TraceKind::entity_loaded).empty(),
                "renewal resumes the same entity in place");
        s.step({});
    }
}

CIRCUIT_TEST("live column access remembers a hopper removed before the chunk stage") {
    constexpr BlockPos hopper{68, 1, 4};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        LivePair s(version);
        s.step({ticket(1, {2, 0}, 2)});
        std::vector<CommandBody> setup{place(hopper, blocks::hopper())};
        for (int i = 0; i < 4; ++i)
            setup.push_back(SummonEntity{"minecraft:tnt", {i * 16 + 4.5, 3., 4.5}, {}});
        const auto before = s.step(std::move(setup), true);
        const auto* be = block_entity_at(before, hopper);
        require(be && be->ticked == before.time, "hopper visited after the four TNT columns");
        // The hopper already evicted column zero. Its removal comes
        // after the write to zero, so that write must miss the window.
        const auto held = s.step({place({2, 1, 4}, blocks::stone()), place(hopper, blocks::air()), RemoveTicket{1}});
        require(column(held).level == ChunkLevel::border && column(held, {4, 0}).level == ChunkLevel::border &&
                column(held, {1, 0}).level == ChunkLevel::unloaded, "only the two misses hold their columns");
        const auto gone = s.step({});
        require(column(gone).level == ChunkLevel::unloaded && column(gone).saved_at == gone.time,
                "the write holds the TNT column for one turn");
    }
}

CIRCUIT_TEST("live column access follows the observed four-column window in entity then command order") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto check = [&](std::array<int, 9> order, std::set<int> immediate) {
            LivePair s(version);
            std::vector<CommandBody> load, spawn, drop;
            for (int i = 0; i < 9; ++i) {
                load.push_back(ticket(i + 1, {i * 6, 0}, 0));
                spawn.push_back(SummonEntity{"minecraft:tnt", {i * 96 + 4.5, 3., 4.5}, {}});
            }
            for (int i : order) drop.push_back(place({i * 96 + 2, 1, 4}, blocks::stone()));
            for (std::uint32_t i = 1; i <= 9; ++i) drop.push_back(RemoveTicket{i});
            s.step(std::move(load));
            s.step(std::move(spawn), true);
            const auto state = s.step(std::move(drop), true);
            const auto next = s.step({});
            for (int i = 0; i < 9; ++i) {
                const ChunkPos pos{i * 6, 0};
                require(column(state, pos).level == (immediate.contains(i) ? ChunkLevel::unloaded : ChunkLevel::border), "access order");
                require(column(next, pos).level == ChunkLevel::unloaded && column(next, pos).saved_at == (immediate.contains(i) ? 3 : 4),
                        "each temporary border expires once");
            }
        };
        check({0, 1, 2, 3, 4, 5, 6, 7, 8}, {});
        check({8, 7, 6, 5, 4, 3, 2, 1, 0}, {5, 6, 7, 8});
        check({8, 0, 7, 6, 5, 4, 3, 2, 1}, {6, 7, 8});
        check({5, 0, 6, 1, 7, 2, 8, 3, 4}, {5, 6, 7, 8});
    }
}
} // namespace
