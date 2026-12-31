// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/server_data.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>

namespace circuit::test {
namespace {
constexpr PlayerKey builder{23, 83};
constexpr BlockPos floor_cell{2, 1, 3}, target{2, 2, 3};

struct PlacementTrial {
    std::unique_ptr<runtime::Engine> strict, oracle;
    Admissions admit;

    explicit PlacementTrial(const VersionBundle& bundle, const runtime::EngineOptions& options = {}) {
        WorldDump initial;
        initial.entity_namespace = entity::Uuid{41, 67};
        initial.next_entity_id = 1;
        strict = runtime::strict_engine_factory()(bundle, 41, options, &initial);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &initial);
        step({ticket(1, {}, 0)});
        step({place(floor_cell, blocks::stone()), place({1, 1, 3}, blocks::stone()),
              PlayerPresence{builder, {1.5, 2, 3.5}}, PlayerMode{builder, 0}});
    }

    void step(std::vector<CommandBody> input) {
        const auto batch = admit(std::move(input));
        strict->advance(batch);
        oracle->advance(batch);
        require(strict->dump() == oracle->dump() && strict->trace() == oracle->trace() &&
                strict->changes() == oracle->changes() && strict->events() == oracle->events() &&
                strict->persistence() == oracle->persistence(), "placed item parity");
    }
};

CIRCUIT_TEST("placed items only report a creative break for halves that exist") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        PlacementTrial trial(bundle);
        trial.step({PlayerMode{builder, 1}});
        const auto top = blocks::door(blocks::DoorKind::oak, Direction::north, true);
        const auto foot = registry_block("red_bed", {{"part", "foot"}, {"facing", "north"}});
        const auto flower = registry_block("sunflower", {{"half", "upper"}});
        for (auto half : {top, foot, flower}) {
            trial.step({place(target, half), PlayerBreak{builder, target, false}});
            const auto effects = of_kind(trial.strict->trace(), TraceKind::level_event);
            require(effects.size() == 1 && effects[0].pos == target && effects[0].a == 2001 &&
                    effects[0].b == half.raw() && effects[0].c == 4, "no break of stone or air at the missing half");
            require(state_at(trial.strict->dump(), floor_cell) == blocks::stone(), "the floor remains");
        }
    }
}
} // namespace
} // namespace circuit::test
