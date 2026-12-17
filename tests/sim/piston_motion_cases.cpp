// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;
constexpr auto ow = DimensionId::overworld;
constexpr BlockPos base{-6, 5, 3}, head{-5, 5, 3}, cargo{-4, 5, 3}, drive{-7, 5, 3}, chest{-3, 5, 3};
constexpr auto east = Direction::east;

template <class Check>
void moving_worlds(Check check) {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {identity_rules, player_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            WorldDump start;
            start.entity_namespace = circuit::entity::Uuid{71, 17};
            start.next_entity_id = 1;
            for (const auto& factory : {runtime::strict_engine_factory(), runtime::server_engine_factory(),
                                        circuit::oracle::oracle_engine_factory()}) {
                auto engine = factory(bundle, 41, {}, &start);
                Admissions admit;
                engine->advance(admit({ticket(1, {-1, 0}, 0)}));
                engine->advance(admit({place(base, blocks::piston(east, true)), place(head, blocks::stone()),
                                       place(chest, blocks::chest())}));
                engine->advance(admit({place(drive, blocks::redstone_block())}));
                check(*engine, admit, [&](const WorldDump& state) { return factory(bundle, 41, {}, &state); });
            }
        }
    }
}

void expect(const runtime::Engine& engine, BlockPos pos, bool extending, bool source) {
    const auto actual = engine.piston_motion_at_start(ow, pos);
    require(actual && actual->facing == east && actual->extending == extending && actual->source == source,
            "direction and both motion flags belong to the previous state");
}

CIRCUIT_TEST("piston motion at tick start survives settlement and distinguishes both sources") {
    moving_worlds([](runtime::Engine& engine, Admissions& admit, auto restore) {
        const auto mid = engine.dump();
        require(state_at(mid, head).is(BlockType::moving_piston) && state_at(mid, cargo).is(BlockType::moving_piston),
                "in-flight head and load");
        require(!engine.piston_motion_at_start(ow, head) && !engine.piston_motion_at_start(ow, cargo),
                "extension happened after the sample");
        auto cold = restore(mid);
        expect(*cold, head, true, true);
        expect(*cold, cargo, true, false);
        require(!cold->piston_motion_at_start(ow, base) && !cold->piston_motion_at_start(ow, chest) &&
                !cold->piston_motion_at_start(DimensionId::the_nether, cargo) && !cold->piston_motion_at_start(ow, {0, 320, 0}),
                "missing coordinates, other block entities and dimensions do not alias");
        const auto off = admit({place(drive, blocks::air())});
        engine.advance(off);
        cold->advance(off);
        require(engine.dump() == cold->dump() && engine.events() == cold->events() && engine.changes() == cold->changes(),
                "sampling and restoration do not change a withdrawal");
        require(state_at(engine.dump(), cargo) == blocks::stone(), "an interrupted push leaves the stone in place");
        for (auto* run : {&engine, cold.get()}) {
            expect(*run, head, true, true);
            expect(*run, cargo, true, false);
            require(!run->piston_motion_at_start(ow, base), "the new moving base is not in the sample");
            run->advance({});
            expect(*run, base, false, true);
            require(!run->piston_motion_at_start(ow, cargo), "no old load after the next tick");
        }
        auto settled = restore(mid);
        settled->advance({});
        settled->advance({});
        expect(*settled, cargo, true, false);
        require(state_at(settled->dump(), cargo) == blocks::stone(), "sample survives normal arrival too");
        settled->advance(off);
        require(!settled->piston_motion_at_start(ow, cargo), "a later pull starts after settlement");
        settled->advance({});
        expect(*settled, base, false, true);
        expect(*settled, head, false, false);
    });
}

CIRCUIT_TEST("piston motion at tick start includes a saved column before it reloads") {
    moving_worlds([](runtime::Engine& engine, Admissions& admit, auto restore) {
        engine.advance(admit({RemoveTicket{1}}));
        engine.advance({});
        require(!engine.block_entity(ow, cargo), "ordinary reads cannot access the unloaded column");
        expect(engine, cargo, true, false);
        const auto saved = engine.dump();
        auto cold = restore(saved);
        expect(*cold, cargo, true, false);
        const auto load = admit({ticket(2, {-1, 0}, 0)});
        for (auto* run : {&engine, cold.get()}) {
            run->advance(load);
            expect(*run, cargo, true, false);
            expect(*run, head, true, true);
            require(run->block_entity(ow, cargo).value().has_value(), "the saved column is live again");
        }
        require(engine.dump() == cold->dump() && engine.events() == cold->events(), "same load after a cold start");
    });
}

CIRCUIT_TEST("the original rules keep opposing piston motions separate across dimensions") {
    constexpr auto nether = DimensionId::the_nether;
    constexpr BlockPos west_base{-2, 5, 3}, west_head{-3, 5, 3}, west_drive{-1, 5, 3};
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(version);
        for (const auto& factory : {runtime::strict_engine_factory(), runtime::server_engine_factory(),
                                    circuit::oracle::oracle_engine_factory()}) {
            auto run = factory(bundle, 41, {}, nullptr);
            run->advance({{1, ticket(1, {-1, 0}, 0), ow}, {2, ticket(2, {-1, 0}, 0), nether}});
            run->advance({{3, place(base, blocks::piston(east)), ow}, {4, place(head, blocks::stone()), ow},
                          {5, place(west_base, blocks::piston(Direction::west)), nether},
                          {6, place(west_head, blocks::stone()), nether}});
            run->advance({{7, place(drive, blocks::redstone_block()), ow},
                          {8, place(west_drive, blocks::redstone_block()), nether}});
            run->advance({});
            // Ordinary retraction leaves the load to settle later in the same tick.
            run->advance({{9, place(drive, blocks::air()), ow}, {10, place(west_drive, blocks::air()), nether}});
            expect(*run, cargo, true, false);
            const auto west = run->piston_motion_at_start(nether, cargo);
            require(west && west->facing == Direction::west && west->extending && !west->source &&
                    !run->piston_motion_at_start(DimensionId::the_end, cargo), "only the named level supplies motion");
            for (auto dimension : {ow, nether})
                require(run->block(dimension, cargo).value() == blocks::stone(), "both loads have arrived");
            run->advance({});
            require(!run->piston_motion_at_start(ow, cargo) && !run->piston_motion_at_start(nether, cargo),
                    "no stale motion in either level");
        }
    }
}
} // namespace
