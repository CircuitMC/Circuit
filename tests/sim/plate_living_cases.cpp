// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto level = DimensionId::overworld;
constexpr auto stone = blocks::pressure_plate(blocks::ButtonKind::stone);
constexpr auto wood = blocks::pressure_plate(blocks::ButtonKind::oak);

struct Plates {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit Plates(std::string_view game, std::string_view rules = portal_rules)
        : bundle(*BundleRegistry::select_for_replay(game, rules).value()) {
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{5, 18};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(1, {}, 1)});
    }

    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
        require(strict->dump() == oracle->dump(), "identical restored plates and scheduled ticks");
    }

    WorldDump step(std::vector<CommandBody> commands = {}) {
        const auto actions = admit(std::move(commands));
        strict->advance(actions);
        oracle->advance(actions);
        auto state = strict->dump();
        const auto other = oracle->dump();
        require(state == other && digest(state) == digest(other), "matching actors and power");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events(), "plate effects");
        require(strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "dirty columns and updates");
        return state;
    }

    void install(std::initializer_list<std::pair<int, BlockState>> plates) {
        std::vector<CommandBody> setup;
        for (const auto& [x, plate] : plates) {
            setup.push_back(place({x, 63, 0}, blocks::stone()));
            setup.push_back(place({x, 64, 0}, plate));
        }
        const auto state = step(std::move(setup));
        for (const auto& [x, plate] : plates)
            require(state_at(state, {x, 64, 0}) == plate, "plate installed on a dry surface");
    }
};

CIRCUIT_TEST("living pressure plates sense animal bodies below the quarter-block ceiling only in the new rules") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        const bool enabled = rules == portal_rules;
        Plates p(game, rules);
        const auto black = blocks::pressure_plate(blocks::ButtonKind::polished_blackstone);
        p.install({{0, stone}, {2, black}, {4, wood}, {6, stone}, {8, stone}, {10, stone}, {16, stone}});
        auto state = p.step({SpawnAnimal{AnimalSpecies::cow, {0.5, 64, 0.5}},
                             SpawnAnimal{AnimalSpecies::chicken, {2.5, 64, 0.5}, -200, 0, 6800},
                             SpawnItem{{4.5, 64, 0.5}, {}, {items::stone, 1}, 10000},
                             SpawnItem{{6.5, 64, 0.5}, {}, {items::stone, 1}, 10000},
                             SpawnAnimal{AnimalSpecies::cow, {8.5, 64.25, 0.5}},
                             SpawnAnimal{AnimalSpecies::cow, {10.5, 64.249999, 0.5}},
                             SpawnAnimal{AnimalSpecies::cow, {15.8, 64, 0.5}}});
        require(state.level(level).entities.size() == 7, "all seven probes reached their first turn");
        for (int x : {0, 2, 10, 16})
            require(state_at(state, {x, 64, 0}).flag() == enabled, "adult, baby, partial height and cross-column");
        require(state_at(state, {4, 64, 0}) == wood.with_flag(true), "wood senses items");
        for (int x : {6, 8}) require(state_at(state, {x, 64, 0}) == stone, "stone ignores items and tangent feet");

        std::vector<CommandBody> remove;
        for (const auto& e : state.level(level).entities) remove.emplace_back(RemoveEntity{e.id});
        state = p.step(std::move(remove));
        for (int i = 2; i <= 19; ++i) {
            if (i == 9) p.open(state);
            state = p.step();
        }
        require(state_at(state, {16, 64, 0}).flag() == enabled, "scheduled stone release is not early");
        require(state_at(state, {4, 64, 0}).flag(), "wood stays on until its original deadline");
        state = p.step();
        for (int x : {0, 2, 4, 10, 16}) require(!state_at(state, {x, 64, 0}).flag(), "released at plus twenty");
    }
}

CIRCUIT_TEST("a suspended armor stand stays quiet when an oak plate is placed at its feet") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Plates p(game);
        constexpr auto kind = GroundSpecies::armor_stand;
        const auto stand = [](double x, bool suspended) {
            return SpawnGroundMob{.species = kind, .position = {x, 64, .5}, .health = 20, .no_gravity = suspended,
                                  .equipment = EquipmentProfile::initial(kind)};
        };
        // clicks.txt puts a plate under a held stand. In sensor_hears a
        // stand with gravity arrives on a stone plate and presses it at once.
        p.install({{4, stone}});
        auto state = p.step({place({0, 63, 0}, blocks::stone()), stand(.5, true)});
        require(state.overworld().entities.size() == 1, "held stand summoned");
        p.open(state);
        state = p.step({place({0, 64, 0}, wood), stand(4.5, false)});
        require(state.overworld().entities.size() == 2, "both stands present");
        require(state_at(state, {0, 64, 0}) == wood, "no tread from a suspended stand");
        require(state_at(state, {4, 64, 0}) == stone.with_flag(true), "ordinary stand presses stone");
    }
}

CIRCUIT_TEST("light and heavy plates recount livestock on the original ten tick schedule") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Plates p(game);
        p.install({{12, blocks::weighted_plate(false)}, {15, blocks::weighted_plate(true)}, {17, stone}});
        std::vector<CommandBody> animals;
        for (int i = 0; i < 14; ++i)
            animals.emplace_back(SpawnAnimal{AnimalSpecies::cow, {i < 3 ? 12.5 : 15.5, 64, 0.5}});
        animals.emplace_back(SpawnAnimal{.species = AnimalSpecies::cow, .position = {17.5, 64, 0.5}, .mobile_cow = true});
        auto state = p.step(std::move(animals));
        require(state.level(level).entities.size() == 15 && state_at(state, {17, 64, 0}).flag(),
                "normal gravity cattle can stand on a plate");
        const auto first = state.time;
        require(state.level(level).ticks.size() == 3, "one scheduled check per pressed plate");
        std::vector<CommandBody> remove;
        for (const auto& e : state.level(level).entities) remove.emplace_back(RemoveEntity{e.id});
        for (int tick = 0; tick < 10; ++tick) {
            require(state.time == first + tick && state_at(state, {12, 64, 0}).level() == 3 &&
                    state_at(state, {15, 64, 0}).level() == 2, "three light, eleven heavy");
            if (tick == 6) p.open(state);
            state = tick ? p.step() : p.step(std::move(remove));
        }
        require(state_at(state, {12, 64, 0}).level() == 0 && state_at(state, {15, 64, 0}).level() == 0 &&
                state_at(state, {17, 64, 0}).flag(), "weighted plates release earlier");
    }
}

CIRCUIT_TEST("players press plates once per turn and absent or spectator avatars do not remain in the count") {
    constexpr PlayerKey a{1, 1}, b{2, 2};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (auto rules : {player_rules, portal_rules}) {
        const bool enabled = rules == portal_rules;
        Plates p(game, rules);
        p.install({{1, wood}, {4, stone}, {8, stone}, {11, stone}, {14, blocks::weighted_plate(false)}});
        auto state = p.step({PlayerPresence{a, {8.5, 64, 0.5}}, PlayerMode{a, 1},
                             PlayerPresence{b, {11.5, 64, 0.5}}, PlayerMode{b, 0}});
        for (int x : {8, 11}) require(state_at(state, {x, 64, 0}).flag() == enabled, "creative and survival");
        state = p.step({PlayerPresence{a, {14.3, 64, 0.5}}, PlayerPresence{b, {14.7, 64, 0.5}}});
        const auto strength = [&](int signal) {
            return state_at(state, {14, 64, 0}).level() == (enabled ? signal : 0);
        };
        require(strength(2), "both players counted when the light plate activates");
        state = p.step({PlayerPresence{b, {4.5, 64, 0.5}, true}});
        require(!state_at(state, {4, 64, 0}).flag() && strength(2), "spectator excluded, count held");
        for (int i = 2; i <= 9; ++i) state = p.step();
        require(strength(2), "no early recount");
        p.open(state);
        state = p.step({PlayerPresence{b, {1.5, 64, 0.5}, true}});
        require(!state_at(state, {1, 64, 0}).flag() && strength(1), "wood also excludes spectators");
        state = p.step({PlayerPresence{b, {14.7, 64, 0.5}}});
        require(strength(1), "arrival does not reschedule an active plate");
        for (int i = 12; i <= 20; ++i) state = p.step();
        require(strength(2), "returned player contributes on the scheduled check");
        state = p.step({PlayerPresence{b, {}, false, false}});
        p.open(state);
        for (int i = 22; i <= 30; ++i) state = p.step();
        require(strength(1), "the offline inventory contributes no pressure");
        state = p.step({PlayerPresence{a, {}, false, false}});
        for (int i = 32; i <= 40; ++i) state = p.step();
        require(strength(0), "empty plate releases");
    }
}

CIRCUIT_TEST("endermite feet press living plates inside the measured footprint and share weighted sensors") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Plates p(game);
        const auto black = blocks::pressure_plate(blocks::ButtonKind::polished_blackstone);
        p.install({{1, stone}, {3, black}, {5, wood}, {7, stone}, {9, stone}, {11, stone},
                   {13, blocks::weighted_plate(false)}, {15, blocks::weighted_plate(true)},
                   {17, stone}, {19, wood}});
        auto state = p.step({SetDifficulty{2}});
        const auto mite = [&](double x, double y = 64) {
            auto& body = state.level(level).entities.emplace_back(EntityKind::endermite);
            body.assign_spawn_id({state.next_entity_id++});
            body.uuid = {41, body.id.value};
            body.position = {x, y, .5};
            body.seeded = true;
            body.own_random = 17;
        };
        mite(1.5);
        mite(3.5);
        mite(5.5);
        mite(8.1375);
        mite(10.13751);
        mite(11.5, 64.25);
        mite(13.5);
        mite(16.1375);
        p.open(state);
        state = p.step({SpawnItem{{13.5, 64, .5}, {}, {items::stone, 1}, 10000},
                        SpawnItem{{17.5, 64, .5}, {}, {items::stone, 1}, 10000},
                        SpawnItem{{19.5, 64, .5}, {}, {items::stone, 1}, 10000}});
        for (auto x : {1, 3, 5, 7, 19})
            require(state_at(state, {x, 64, 0}).flag(), "wood, stone and a partial overlap");
        for (auto x : {9, 11, 17})
            require(state_at(state, {x, 64, 0}) == stone, "beyond edge, tangent or a dropped item");
        require(state_at(state, {13, 64, 0}).level() == 2 && state_at(state, {15, 64, 0}).level() == 1,
                "mixed weight and the edge of the next column");
        p.open(state);
        state = p.step({SetDifficulty{0}});
        for (int i = 1; i < 20; ++i) state = p.step();
        require(!state_at(state, {1, 64, 0}).flag() && !state_at(state, {15, 64, 0}).level() &&
                state_at(state, {13, 64, 0}).level() == 1, "only the item remains after peaceful removal");
    }
}

CIRCUIT_TEST("a dying endermite still counts on a fresh pressure plate until removal") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Plates p(game);
        p.install({{1, stone}, {3, blocks::weighted_plate(false)}});
        auto state = p.step({SetDifficulty{2}});
        for (auto x : {1.5, 3.5}) {
            auto& body = state.level(level).entities.emplace_back(EntityKind::endermite);
            body.assign_spawn_id({state.next_entity_id++});
            body.uuid = {32, body.id.value};
            body.position = {x, 64, .5};
            body.seeded = true;
            body.endermite().health = 0;
        }
        p.open(state);
        state = p.step({SpawnItem{{3.5, 64, .5}, {}, {items::stone, 1}, 10000}});
        require(state_at(state, {1, 64, 0}).flag() && state_at(state, {3, 64, 0}).level() == 2, "still in contact");
        for (int i = 2; i <= 20; ++i) state = p.step();
        state = p.step();
        require(!state_at(state, {1, 64, 0}).flag() && state_at(state, {3, 64, 0}).level() == 1,
                "the next scheduled scan sees the item alone");
    }
}
} // namespace
