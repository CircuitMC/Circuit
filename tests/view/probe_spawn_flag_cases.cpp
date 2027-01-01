// SPDX-License-Identifier: AGPL-3.0-only
// The shares of creatures/spawn_flags. Single draws differ.
#include "avatar_fixture.hpp"
#include "probe.hpp"
#include <cmath>

namespace circuit::test::avatar {
namespace {
using auth::Json;

struct Tally {
    int babies{}, breakers{}, collectors{};
};

Tally recorded(const Json& value) {
    Tally out;
    for (const auto& [name, cell] : value.find("tally")->members()) {
        const auto count = static_cast<int>(cell.as_number());
        if (name.contains("IsBaby")) out.babies += count;
        if (name.contains("CanBreakDoors")) out.breakers += count;
        if (name.contains("CanPickUpLoot")) out.collectors += count;
    }
    return out;
}

Tally summoned(const std::string& version, const std::string& name, int count) {
    std::istringstream words(name);
    std::string kind, difficulty, age;
    words >> kind >> difficulty >> age;
    const auto& bundle = **BundleRegistry::select_for_replay("java-" + version, portal_rules);
    WorldDump state;
    state.entity_namespace = entity::Uuid{161, 84};
    state.next_entity_id = 1;
    runtime::EngineOptions options;
    options.overworld_floor_y = 63;
    const auto engine = runtime::strict_engine_factory()(bundle, 0, options, &state);
    Admissions admit;
    engine->advance(admit({ticket(11, {}, 1), SetGameRule{"doMobSpawning", 0}, SetGameRule{"doDaylightCycle", 0},
                           SetDifficulty{static_cast<std::uint8_t>(difficulty == "easy" ? 1 : difficulty == "normal" ? 2 : 3)},
                           SetDayTime{age == "new" ? 18000 : 3618000}}));
    Tally out;
    for (int n = 0; n < count; n += 64) {
        std::vector<CommandBody> group;
        (void)engine->visit_loaded_entities(level, [&](const Entity& e) { group.push_back(RemoveEntity{e.id}); });
        for (int i = 0; i < 64; ++i) {
            const Vec3 at{.5 + i % 8, 64., .5 + i / 8};
            if (kind == "zombie_villager") group.push_back(SpawnResident{.position = at, .natural = true, .infected = true});
            else group.push_back(SpawnZombie{.position = at, .natural = true, .drowned = kind == "drowned",
                                             .zombified_piglin = kind == "zombified_piglin", .husk = kind == "husk"});
        }
        engine->advance(admit(std::move(group)));
        (void)engine->visit_loaded_entities(level, [&](const Entity& e) {
            if (!e.zombie_family()) return;
            out.babies += e.zombie().baby;
            out.breakers += e.zombie().can_break_doors;
            out.collectors += e.zombie().can_pick_up_loot;
        });
    }
    return out;
}

// Two samples of one share are this many deviations apart.
double apart(double a, double of, double b, double out_of) {
    const double share = (a + b) / (of + out_of);
    return share > 0 ? std::abs(a / of - b / out_of) / std::sqrt(share * (1 - share) * (1 / of + 1 / out_of)) : 0;
}

CIRCUIT_TEST("as many undead as recorded break doors and pick up loot, by difficulty and day") {
    constexpr int ours = 1280;
    for (const auto* version : {"1.21.4", "1.21.8"})
        replay_probe("creatures/spawn_flags", version, [&](const std::string& name, const Json& value) -> std::string {
            const auto wanted = recorded(value), got = summoned(version, name, ours);
            const auto of = value.find("count")->as_number();
            const auto far = [&](const char* what, int a, int b) {
                return (a == 0 && b > 4) || apart(a, of, b, ours) > 4
                           ? std::format("{} of {} {}, recorded {} of {}", b, ours, what, a, of) : std::string();
            };
            auto problem = far("are babies", wanted.babies, got.babies);
            if (problem.empty()) problem = far("break doors", wanted.breakers, got.breakers);
            if (problem.empty()) problem = far("pick up loot", wanted.collectors, got.collectors);
            return problem;
        });
}
} // namespace
} // namespace circuit::test::avatar
