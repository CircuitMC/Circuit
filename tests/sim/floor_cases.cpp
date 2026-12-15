// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

CIRCUIT_TEST("flat worlds generate only new overworld columns and preserve holes after restore") {
    constexpr auto level = DimensionId::overworld;
    constexpr BlockPos p{-16, 13, -1};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        runtime::EngineOptions options;
        options.overworld_floor_y = p.y;
        const auto strict = runtime::strict_engine_factory();
        const auto oracle = circuit::oracle::oracle_engine_factory();
        auto actual = strict(bundle, 7, options, nullptr);
        auto reference = oracle(bundle, 7, options, nullptr);
        Admissions admit;
        const auto step = [&](std::vector<Command> batch) {
            actual->advance(batch);
            reference->advance(batch);
            require(actual->dump() == reference->dump() && actual->trace() == reference->trace(), "generation state and events");
            require(actual->persistence() == reference->persistence() && actual->changes() == reference->changes(), "terrain publication");
        };
        const auto column = chunk_of(p);
        step(admit({ticket(1, column, 0), ticket(2, column, 0)}, [](auto i) { return i ? DimensionId::the_nether : level; }));
        require(actual->block(level, p) == blocks::stone() && actual->block(DimensionId::the_nether, p) == blocks::air() &&
                of_kind(actual->trace(), TraceKind::block_changed).empty(), "only overworld terrain, without a placement");
        step(admit({place(p, blocks::air()), RemoveTicket{1}}));
        const auto saved = actual->dump();
        actual = strict(bundle, 7, options, &saved);
        step(admit({ticket(3, column, 0), ticket(4, {7, 0}, 0)}));
        require(actual->block(level, p) == blocks::air() && actual->block(level, {112, p.y, 0}) == blocks::stone(), "no refill");
        step({});
        require(actual->light(level, p) == reference->light(level, p), "restored light");
        options.overworld_floor_y = bundle.world.min_y - 1;
        for (const auto& factory : {strict, oracle}) {
            bool bad = false;
            try { factory(bundle, 7, options, nullptr); } catch (const std::invalid_argument&) { bad = true; }
            require(bad, "floor outside build height");
        }
    }
}
} // namespace
