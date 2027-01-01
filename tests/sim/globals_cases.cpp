// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

CIRCUIT_TEST("each release restores all its ordinary game rules and forgets writes of the defaults") {
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{3, 9};
        initial.next_entity_id = 1;
        auto strict = runtime::strict_engine_factory()(bundle, 7, {}, &initial);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &initial);
        Admissions admit;
        const auto step = [&](std::vector<CommandBody> changes) {
            const TickInput input{strict->time() + 1, admit(std::move(changes))};
            const auto replay = decode_tick_input(encode_tick_input(input));
            require(replay == input, "recorded rule writes");
            strict->advance(input.commands);
            oracle->advance(replay->commands);
            auto state = strict->dump();
            require(state == oracle->dump() && strict->trace() == oracle->trace(), "same world and command results");
            return state;
        };

        std::map<std::string, std::int32_t> expected;
        std::vector<CommandBody> changes, defaults;
        for (const auto& rule : bundle.schema.game_rules) {
            if (rule.experimental) continue;
            const std::string name(rule.name);
            const auto value = rule.default_value == 0 ? 1 : 0;
            expected.emplace(name, value);
            changes.emplace_back(SetGameRule{name, value});
            defaults.emplace_back(SetGameRule{name, rule.default_value});
        }
        // The game_rules rows in tests/fixtures/registries/java-*.txt.
        const bool modern = bundle.protocol == 772;
        require(expected.size() == (modern ? 55u : 52u), "ordinary rules in this release");
        for (const auto* name : {"allowFireTicksAwayFromPlayer", "locatorBar", "tntExplodes"}) {
            require(expected.contains(name) == modern, name);
            if (!modern) changes.emplace_back(SetGameRule{name, 1});
        }
        changes.emplace_back(SetGameRule{"minecartMaxSpeed", 9});
        const auto saved = step(std::move(changes));
        require(saved.game_rules == expected && of_kind(strict->trace(), TraceKind::command_rejected).size() == (modern ? 1u : 4u),
                "only unavailable rules refused");
        strict = runtime::strict_engine_factory()(bundle, 7, {}, &saved);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &saved);
        require(strict->dump().game_rules == expected && oracle->dump().game_rules == expected, "restored overrides");
        require(step(std::move(defaults)).game_rules.empty(), "the saved map only needs overrides");
    }
}

CIRCUIT_TEST("engine globals and borrowed maps describe one completed tick without a dump") {
    WorldDump initial;
    initial.last_map_id = 7;
    initial.maps.resize(2);
    initial.maps[0].id = 2;
    initial.maps[1].id = 7;
    initial.maps[1].colors.back() = 8;
    for (const auto* id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_simulation(id);
        for (const auto& factory : {runtime::strict_engine_factory(), runtime::server_engine_factory(),
                                    circuit::oracle::oracle_engine_factory()}) {
            auto engine = factory(bundle, 7, {}, &initial);
            const auto before = engine->globals();
            require(before.daylight_cycle && before.day_time == 0 && !before.weather.raining, "default globals");
            const auto maps = [&] {
                for (const auto& map : initial.maps) {
                    const auto* view = engine->map(map.id);
                    require(view && *view == map && view == engine->map(map.id), "borrowed map by id");
                }
                for (const auto missing : {-1, 0, 3, 8}) require(!engine->map(missing), "absent map");
            };
            maps();
            Admissions admit;
            engine->advance(admit({SetGameRule{"doDaylightCycle", 0}, SetDayTime{6000}, SetWeather{WeatherKind::rain, 100}}));
            const auto state = engine->dump();
            require(engine->globals() == runtime::Globals{state.weather, state.day_time, false} &&
                    state.day_time == 6000 && state.weather.raining && !before.weather.raining, "updated projection");
            maps();
        }
    }
}
} // namespace
