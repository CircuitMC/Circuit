// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/runtime/strict.hpp>
#include <cmath>

namespace {
using namespace circuit::test;
namespace runtime = circuit::runtime;

// Both engines behind one border around the origin.
struct Yard {
    const VersionBundle& bundle;
    Admissions admit;
    std::unique_ptr<runtime::Engine> strict, oracle;

    explicit Yard(const char* game, double diameter = 20) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{3, 9};
        initial.next_entity_id = 1;
        strict = runtime::strict_engine_factory()(bundle, 7, {}, &initial);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, {}, &initial);
        WorldBorder border;
        border.rest(diameter);
        step({ticket(1, {}, 2), WorldBorderChange{0, border}});
    }
    WorldDump step(std::vector<CommandBody> bodies = {}) {
        const TickInput input{strict->time() + 1, admit(std::move(bodies))};
        const auto decoded = decode_tick_input(encode_tick_input(input));
        require(decoded == input, "recorded input");
        strict->advance(input.commands);
        oracle->advance(decoded->commands);
        auto state = strict->dump();
        require(first_difference(state, oracle->dump()).empty() && strict->trace() == oracle->trace(), "both engines agree");
        return state;
    }
    const std::vector<Entity>& actors() { return (last = strict->dump()).level(DimensionId::overworld).entities; }
    WorldDump last;
};

bool near(double a, double b) { return std::abs(a - b) < 1e-9; }

CIRCUIT_TEST("the border throws an arrow back with a tenth of its speed") {
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) {
        Yard yard(game);
        yard.step({SummonEntity{"minecraft:arrow", {8.5, 55.5, 3.5}, {.8, .2, 0}}});
        // Position after each tick of the official servers, there from y 0.5.
        constexpr double path[][2]{{9.3, .7}, {9.999990000000253, .8480000019073486}, {9.921581998489632, .7833480015773773},
                                   {9.843958076246361, .6693425206341361}, {9.767110392485243, .5064770934130864}};
        int tick = 0;
        for (const auto& [x, y] : path) {
            const auto at = yard.actors().at(0).position;
            require(near(at.x, x) && near(at.y, y + 55) && at.z == 3.5, "arrow in tick " + std::to_string(++tick));
            yard.step();
        }
    }
}

CIRCUIT_TEST("a snowball ends at the border from inside and passes it from outside") {
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) {
        Yard yard(game);
        yard.step({SummonEntity{"minecraft:snowball", {9.5, 55, 3.5}, {.8, .2, 0}},
                   SummonEntity{"minecraft:snowball", {14.5, 55, 3.5}, {-.8, .2, 0}}});
        yard.step();
        require(yard.actors().size() == 1, "one of them is gone");
        for (int n = 0; n < 7; ++n) yard.step();
        require(yard.actors().size() == 1 && yard.actors().at(0).position.x < 9, "the other came in");
    }
}

CIRCUIT_TEST("bodies inside stop at the border rounded outward to a whole block") {
    // Measured on both official servers with a motion of 0.8 a tick.
    struct Trial { double diameter, start, end; };
    for (const auto* game : {"java-1.21.4", "java-1.21.8"})
        for (const auto& [diameter, start, end] : {Trial{20, 9.5, 9.875}, Trial{20, 9.875, 9.875}, Trial{20.8, 9.9, 10.875},
                                                   Trial{20.8, 10.8, 10.875}, Trial{20.8, 10.9, 0}, Trial{20, 9.9, 0}})
            for (const double side : {1., -1.}) {
                Yard yard(game, diameter);
                SpawnItem item{{side * start, 55, .5}, {side * .8, 0, 0}, {items::stone, 1}, 32767, 0, true, true};
                yard.step({item});
                for (int n = 0; n < 6; ++n) yard.step();
                const auto x = side * yard.actors().at(0).position.x;
                require(end ? near(x, end) : x > start + 1.5, "start " + std::to_string(start) + " end " + std::to_string(x));
            }
}

CIRCUIT_TEST("pistons move blocks out of the border and none that is beyond it") {
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) {
        Yard yard(game);
        const auto stone = blocks::stone();
        std::vector<CommandBody> build{place({9, 5, 0}, stone), place({12, 5, 4}, stone)};
        for (const BlockPos at : {BlockPos{8, 5, 0}, BlockPos{9, 5, 2}, BlockPos{11, 5, 4}}) {
            build.push_back(place(at, blocks::piston(Direction::east, false)));
            build.push_back(place(at.relative(Direction::up), blocks::redstone_block()));
        }
        yard.step(std::move(build));
        for (int n = 0; n < 8; ++n) yard.step();
        const auto state = yard.strict->dump();
        require(state_at(state, {8, 5, 0}).flag(), "the inner piston extends");
        require(state_at(state, {10, 5, 0}).is(BlockType::moving_piston), "its load never settles outside");
        require(!state_at(state, {9, 5, 2}).flag() && state_at(state, {10, 5, 2}).is_air(), "no head across the border");
        require(!state_at(state, {11, 5, 4}).flag() && state_at(state, {12, 5, 4}) == stone, "nothing outside moves");
    }
}

CIRCUIT_TEST("a hopper beyond the border rests while one in the same column works") {
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) {
        Yard yard(game);
        std::vector<CommandBody> build;
        for (const int x : {6, 12})
            append(build, {place({x, 5, 0}, blocks::chest()), place({x, 6, 0}, blocks::hopper()), insert({x, 6, 0}, 0, items::stone, 4)});
        yard.step(std::move(build));
        for (int n = 0; n < 40; ++n) yard.step();
        const auto state = yard.strict->dump();
        const auto count = [&](BlockPos at) { return state_at(state, at).is_air() ? -1 : int(block_entity_at(state, at)->slots.at(0).count); };
        require(count({6, 5, 0}) == 4 && count({6, 6, 0}) == 0, "inside");
        require(count({12, 5, 0}) == 0 && count({12, 6, 0}) == 4, "outside");
    }
}

// Distances and wounds measured on both official servers; the edge is at 10.
CIRCUIT_TEST("only a player who cannot fly is wounded beyond the buffer, by distance") {
    constexpr PlayerKey player{33, 77};
    struct Trial { double x; float amount; float wound; std::uint8_t mode{}; };
    for (const auto* game : {"java-1.21.4", "java-1.21.8"})
        for (const auto& t : {Trial{14.9, 1, 0}, Trial{15.1, .2f, 1}, Trial{15.1, 0, 0}, Trial{30.5, .2f, 3}, Trial{18.5, 1, 3},
                              Trial{25.5, 1, 10}, Trial{25.5, 1, 10, 2}, Trial{25.5, 1, 0, 1}, Trial{25.5, 1, 0, 3},
                              Trial{25.5, 3e38f, 20}}) {
            Yard yard(game);
            WorldBorder border = yard.strict->globals().border;
            border.damage = t.amount;
            const auto x = static_cast<std::int32_t>(std::floor(t.x));
            yard.step({WorldBorderChange{0, border}, SetGameRule{"naturalRegeneration", 0}, place({x, 63, 0}, blocks::stone()),
                       PlayerPresence{player, {t.x, 64, .5}}, PlayerMode{player, t.mode, t.mode == 2}});
            int wounds = 0;
            for (int n = 0; n < 9; ++n) {
                yard.step();
                wounds += static_cast<int>(of_kind(yard.strict->events(), TraceKind::player_hurt).size());
            }
            const auto life = yard.strict->player(player)->avatar->living;
            const auto health = life.health;
            require(std::isfinite(life.last_hurt), "a wound that a save can hold");
            require(health == 20 - t.wound && wounds <= 1, std::to_string(t.x) + " health " + std::to_string(health));
        }
}

CIRCUIT_TEST("a shrinking border reaches the same player after a mid-move restore") {
    constexpr PlayerKey player{33, 77};
    for (const auto* game : {"java-1.21.4", "java-1.21.8"}) {
        Yard yard(game, 100);
        auto border = yard.strict->globals().border;
        border.damage = 1;
        border.move(20, 1000);
        yard.step({WorldBorderChange{0, border}, SetGameRule{"naturalRegeneration", 0}, place({25, 63, 0}, blocks::stone()),
                   PlayerPresence{player, {25.5, 64, .5}}, PlayerMode{player, 0}});
        const auto saved = yard.step({WorldBorderChange{500}});
        require(saved.border.size() == 60 && yard.strict->player(player)->avatar->living.health == 20,
                "still inside at the halfway point");
        // Continue the runtime and reopen the oracle. The final edge and
        // wound are the recorded x=25.5 case above, without moving the player.
        yard.oracle = circuit::oracle::oracle_engine_factory()(yard.bundle, 7, {}, &saved);
        const auto end = yard.step({WorldBorderChange{500}});
        require(!end.border.moving() && end.border.size() == 20 && yard.strict->player(player)->avatar->living.health == 10,
                "ten damage beyond the five-block buffer");
    }
}

CIRCUIT_TEST("a pit is too full with one body more than the rule allows") {
    // Pigs in one cell on both official servers: rule, bodies, wounded.
    struct Trial { int rule, count; bool wounded; };
    for (const auto* game : {"java-1.21.4", "java-1.21.8"})
        for (const auto& t : {Trial{3, 3, false}, Trial{3, 4, true}, Trial{24, 24, false}, Trial{24, 25, true}, Trial{1, 1, false},
                              Trial{1, 2, true}, Trial{0, 25, false}, Trial{-1, 25, false}}) {
            Yard yard(game);
            std::vector<CommandBody> build{SetGameRule{"maxEntityCramming", t.rule}, place({4, 9, 4}, blocks::stone())};
            for (const auto side : {Direction::north, Direction::south, Direction::west, Direction::east})
                for (int y = 10; y < 12; ++y) build.push_back(place(BlockPos{4, y, 4}.relative(side), blocks::stone()));
            for (int i = 0; i < t.count; ++i) build.push_back(SpawnAnimal{AnimalSpecies::pig, {4.5, 10, 4.5}});
            yard.step(std::move(build));
            require(yard.actors().size() == static_cast<std::size_t>(t.count), std::to_string(yard.actors().size()) + " pigs of " + std::to_string(t.count));
            for (int n = 0; n < 40; ++n) yard.step();
            const bool wounded = std::ranges::any_of(yard.actors(), [](const Entity& e) { return e.kind != EntityKind::pig || e.animal_health() < 10; }) ||
                                 yard.actors().size() != static_cast<std::size_t>(t.count);
            require(wounded == t.wounded, "rule " + std::to_string(t.rule) + " with " + std::to_string(t.count));
        }
}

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
