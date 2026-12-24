// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

CIRCUIT_TEST("the engine advances the border only by recorded time and restores it mid-move") {
    WorldDump initial;
    initial.entity_namespace = circuit::entity::Uuid{3, 9};
    initial.next_entity_id = 1;
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        std::vector<WorldDump> ends;
        for (const auto& factory : {runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            auto engine = factory(bundle, 7, {}, &initial);
            Admissions admit;
            WorldBorder border;
            border.rest(100);
            border.move(200, 1000);
            engine->advance(admit({WorldBorderChange{0, border}}));
            require(engine->globals().border == border, "the new state");
            engine->advance(admit({}));
            require(engine->globals().border.elapsed == 0, "a tick alone passes no time");
            engine->advance(admit({WorldBorderChange{250}}));
            require(engine->globals().border.size() == 125, "a quarter of the move");
            const auto half = engine->dump();
            auto again = factory(bundle, 7, {}, &half);
            for (auto* run : {engine.get(), again.get()}) {
                Admissions next = admit;
                run->advance(next({WorldBorderChange{5000}}));
                require(!run->globals().border.moving() && run->globals().border.size() == 200, "at rest");
            }
            require(first_difference(engine->dump(), again->dump()).empty(), "the same after a restart");
            ends.push_back(engine->dump());
        }
        require(first_difference(ends[0], ends[1]).empty(), "the reference agrees");
    }
}
} // namespace
