// SPDX-License-Identifier: AGPL-3.0-only
#include "../../tools/bench/workload.hpp"
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include <algorithm>
#include <fstream>
#include <iterator>

namespace {
using namespace circuit;
using namespace circuit::contracts;
using test::require;

const auto& release(std::string_view name = "java-1.21.8") {
    return **BundleRegistry::select_for_simulation(name);
}

void rejected(std::string_view source, Tick ticks = 1) {
    try {
        static_cast<void>(bench::constructed(release(), source, ticks));
    } catch (const std::invalid_argument&) {
        return;
    }
    require(false, "bad benchmark input accepted");
}
} // namespace

CIRCUIT_TEST("benchmark inputs keep same-tick order across setup and periodic actions") {
    const auto w = bench::constructed(release(), R"(# intentionally unordered
settle 3
ticket 7 0 0 0
rule randomTickSpeed 3
every 2 1 use 4 0 0
at 1 set 1 0 0 minecraft:stone
at 0 set 2 0 0 minecraft:stone
at 1 set 3 0 0 minecraft:stone
every 1 0 use 5 0 0
)", 2);
    const auto& ticks = w.replay.ticks;
    require(ticks.size() == 5 && w.settle == 3 && w.peak == 4, "the window starts after settle");
    std::uint64_t id = 0;
    for (const auto& tick : ticks)
        for (const auto& cmd : tick.commands) require(cmd.admission == ++id, "global execution order");
    require(ticks[0].commands.size() == 4 && contracts::get<AddTicket>(ticks[0].commands[0].body).ticket == 7,
            "ticket before fixture rules");
    require(ticks[1].commands.size() == 2 && contracts::get<SetBlock>(ticks[1].commands[0].body).pos.x == 2
            && contracts::get<SetGameRule>(ticks[1].commands[1].body).value == 3, "action before rule override");
    const auto& third = ticks[2].commands;
    require(third.size() == 4 && contracts::get<SetBlock>(third[0].body).pos.x == 1 && contracts::get<SetBlock>(third[1].body).pos.x == 3
            && contracts::get<UseBlock>(third[2].body).pos.x == 4 && contracts::get<UseBlock>(third[3].body).pos.x == 5,
            "fixed actions first and file order within each group");
    require(ticks[3].commands.size() == 1 && ticks[4].commands.size() == 2, "absolute phases continue across settle");
}

CIRCUIT_TEST("benchmark setup keeps a large batch intact without changing ordinary replay limits") {
    std::string source = "ticket 1 0 0 0\nsettle 2\n";
    for (std::size_t i = 0; i < bench::max_setup_batch; ++i) source += "at 0 use 0 0 0\n";
    const auto w = bench::constructed(release(), source, 1);
    require(w.peak == bench::max_setup_batch && w.replay.ticks[1].commands.size() == w.peak
            && w.replay.ticks[2].commands.empty(), "one batch at the original setup tick");
    require(ReplayLimits{}.max_commands_per_tick == 4096 && !encode_replay(w.replay), "normal replay keeps its limit");
    rejected(source + "at 0 use 0 0 0\n");
    std::string window = "ticket 1 0 0 0\nsettle 2\n";
    for (int i = 0; i < 4097; ++i) window += "every 1 0 use 0 0 0\n";
    rejected(window);
}

CIRCUIT_TEST("benchmark floor covers the ticket border before setup without placing blocks") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto w = bench::constructed(release(version), R"(settle 2
ticket 4 -1 0 1 player
presence 4 -7.5 -7 8.5
floor -8
at 0 set -8 -8 8 minecraft:air
rule randomTickSpeed 3
)", 1);
        auto engine = bench::prepare(w, oracle::oracle_engine_factory());
        const auto state = engine->dump();
        const auto& level = state.overworld();
        require(state.time == 2 && state.tickets.size() == 2 && level.presences.size() == 1, "both player tickets");
        require(level.presences.front().player == PlayerKey{4, 0}, "the file id is the high half of the player key");
        require(state.tickets[0].type == TicketType::player_loading && state.tickets[0].radius == 1
                && state.tickets[1].type == TicketType::player_simulation && state.tickets[1].level == 30
                && !state.tickets[1].radius, "simulation ticket uses the smaller distance");
        require(level.chunks.size() == 49 && level.blocks.size() == 49 * 256 - 1, "setup removed one generated block");
        require(engine->changes().blocks.size() == 1 && level.ticks.empty(), "no placement side effects from the floor");
        require(engine->block(DimensionId::overworld, {-64, -8, -48}) == gameplay::blocks::stone(), "negative border");
        require(engine->block(DimensionId::overworld, {47, -8, 63}) == gameplay::blocks::stone(), "positive border");
        require(gameplay::game_rule_value(w.bundle, state.game_rules, "randomTickSpeed") == 3, "tick 2 override");
    }
}

CIRCUIT_TEST("benchmark rejects invalid windows and malformed actions before execution") {
    const std::string header = "ticket 1 0 0 0\nsettle 2\n";
    for (const auto bad : {"settle 60", "floor -8\nnorules", "floor -8\nfloor -8", "floor 99999", "rule unknown 3",
                           "ticket 2 0 0 0player", "at 0 use 1-1 1", "presence 1 0 1e99 0", "floor 0 minecraft:chest",
                           "ticket 2 0 0 256", "presence 3 inf 0 0", "at 1 set 1 2 3 unknown", "at 1 insert 0 0 0 256 minecraft:stone 1",
                           "at 0 use 1 2", "every 0 0 use 0 0 0", "every 1 1 use 0 0 0", "at 2 use 0 0 0",
                           "at 0 use 0 0 0 trailing", "unknown"}) rejected(header + bad);
    rejected(header, 0);
    rejected(header, bench::max_ticks + 1);
    rejected("settle 2\n");
    rejected("ticket 1 0 0 0\n");
    const auto w = bench::constructed(release(), header + "norules\n", 1);
    require(w.replay.ticks.front().commands.size() == 1, "norules disables all fixture overrides");
}

CIRCUIT_TEST("recorded benchmark uses the target bundle and the fixture's settle time") {
    std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/workloads/water_flood.ctrace");
    const std::string input(std::istreambuf_iterator<char>(file), {});
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto w = bench::recorded(release(version), input, 32);
        require(w.replay.bundle_id == version && w.options.level_random_seed == 0 && w.options.sequence_seed == 0,
                "resolve the actions against the requested release and fixture seeds");
        require(w.settle == 5 && w.replay.ticks.back().tick == 37 && w.peak == 4096, "load plus setup plus three ticks");
        require(w.replay.ticks[1].commands.size() == 4096 && w.replay.ticks[2].commands.size() == 16, "two setup batches");
    }
}

CIRCUIT_TEST("benchmark work counts rejection sampling even on a column with no block changes") {
    for (const auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto w = bench::constructed(release(version), R"(settle 2
ticket 1 0 0 0 forced
presence 1 8 1 8
rule randomTickSpeed 3
)", 1);
        const auto factory = oracle::oracle_engine_factory();
        auto state = bench::prepare(w, factory)->dump();
        // The first 31-bit draw is 2^31 - 1, outside the largest multiple
        // of 48. The radius-zero forced ticket runs precipitation checks
        // in nine block-ticking columns near the player in 1.21.4 and
        // one entity-ticking column in 1.21.8. Each needs three successes.
        state.level(DimensionId::overworld).random = 142368275371844ULL;
        auto engine = factory(w.bundle, w.replay.seed, w.options, &state);
        const auto& input = w.replay.ticks.back();
        engine->advance(input.commands);
        const auto tick = bench::tick_work(*engine, input);
        require(!tick.blocks && !tick.events && !tick.commands, "no visible changes");
        const bool near_player = std::string_view(version) == "java-1.21.4";
        require(tick.draws == (near_player ? 28 : 4), "include the rejected draw");
        require(engine->dump().overworld().random == (near_player ? 104021874664800ULL : 59440590197896ULL),
                "raw draws agree with the saved level random");
    }
}
