// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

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
