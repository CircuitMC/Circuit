// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>

namespace circuit::test::dispenser {
namespace rt = circuit::runtime;

struct Rack {
    const VersionBundle& bundle;
    DimensionId level;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    rt::EngineOptions options;

    Rack(std::string_view game, DimensionId host, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(game, rules)), level(host) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{7, 29};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(22, {}, 0)});
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 23, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 23, options, &state);
        require(strict->dump() == oracle->dump(), "identical restored dispenser racks");
    }
    WorldDump step(std::vector<CommandBody> commands = {}) {
        const auto list = admit(std::move(commands), [&](std::size_t) { return level; });
        strict->advance(list);
        oracle->advance(list);
        const auto state = strict->dump();
        const auto expected = oracle->dump();
        require(state == expected && digest(state) == digest(expected) &&
                strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "same dispenser result, trace, level random state and dirty columns");
        return state;
    }
};
} // namespace circuit::test::dispenser
