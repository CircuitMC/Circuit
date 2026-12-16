// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

CIRCUIT_TEST("sparse sequences retain idle levels across strict and reference snapshots") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        WorldDump state;
        state.next_entity_id = 1;
        const auto empty = state;
        constexpr auto ow = DimensionId::overworld, nether = DimensionId::the_nether;
        for (const auto dimension : {ow, nether}) {
            auto& level = state.level(dimension);
            level.random = 13;
            level.random_tick = 51;
            level.sequences.emplace_back("minecraft:blocks/stone", RandomSequence{17, 35});
        }
        state.level(DimensionId::the_end);
        canonicalize(state);
        require(state.levels.size() == 2 && digest(state) != digest(empty), "only sequence-bearing levels remain");
        require(runtime::persistence_between(empty, state) == runtime::PersistenceChanges{false, {ow, nether}, {}},
                "level headers change without column writes");
        auto strict = restore_engine(bundle, 7, state);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &state);
        require(strict->dump() == state && oracle->dump() == state, "both initial snapshots include the sequences");
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> commands) {
            const auto batch = admit(std::move(commands));
            strict->advance(batch);
            oracle->advance(batch);
            const auto now = strict->dump();
            require(now == oracle->dump() && strict->trace() == oracle->trace() && strict->persistence() == oracle->persistence(),
                    "same state and tick output after a strict restart");
            for (auto dimension : {ow, nether})
                require(now.level(dimension).sequences == state.level(dimension).sequences, "retain both level streams");
            strict = restore_engine(bundle, 7, now);
        };
        step({});
        step({});
        step({AddTicket{1, {}, 0, TicketType::unknown, 33}});
        require(strict->dump().overworld().chunks.size() == 1 && strict->dump().level(nether).chunks.empty(),
                "only the overworld was activated");
        step({RemoveTicket{1}});
        step({});
    }
}
} // namespace
