// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
constexpr auto surface = DimensionId::overworld;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

struct Replay {
    const VersionBundle& bundle;
    std::unique_ptr<circuit::runtime::Engine> strict, oracle;
    Admissions admit;

    explicit Replay(const VersionBundle& b) : bundle(b),
        strict(circuit::runtime::strict_engine_factory()(b, 5, {}, nullptr)),
        oracle(circuit::oracle::oracle_engine_factory()(b, 5, {}, nullptr)) {}

    void restart(const WorldDump& state) {
        strict = circuit::runtime::strict_engine_factory()(bundle, 5, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 5, {}, &state);
        require(strict->dump() == oracle->dump(), "restored states");
    }

    WorldDump step(std::vector<CommandBody> bodies = {}) {
        const auto commands = admit(std::move(bodies));
        strict->advance(commands);
        oracle->advance(commands);
        const auto got = strict->dump(), expected = oracle->dump();
        require(got.overworld().random == expected.overworld().random, "precipitation and rule random draws");
        require(got.overworld().random_tick == expected.overworld().random_tick, "random position generator");
        require(got == expected && digest(got) == digest(expected), "canonical state");
        require(strict->trace() == oracle->trace(), "phase and root order");
        require(strict->changes() == oracle->changes() && strict->events() == oracle->events() &&
                strict->persistence() == oracle->persistence(), "state, events and dirty columns");
        return got;
    }
};

CIRCUIT_TEST("active columns keep the stone precipitation draws before the wheat picks") {
    for (auto version : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(version);
        Replay replay(b);
        const PlayerPresence near{{1, 2}, {8.5, 2, 8.5}};
        const auto start = replay.step({ticket(1, {0, 0}, 0), ticket(2, {1, 0}, 0), near});
        require(game_rule_value(b, start.game_rules, "randomTickSpeed") == 3, "default random ticks");
        std::vector<CommandBody> setup{place({0, 0, 0}, blocks::stone())};
        const auto soil = registry_block("farmland", {{"moisture", "7"}});
        for (int x = 16; x < 32; ++x)
            for (int z = 0; z < 16; ++z) {
                setup.push_back(place({x, -1, z}, soil));
                setup.push_back(place({x, 0, z}, blocks::wheat()));
            }
        auto state = replay.step(std::move(setup));
        for (int i = 0; i < 300; ++i) {
            if (i == 32 || i == 70) replay.restart(state);
            std::vector<CommandBody> inputs;
            if (i == 35) inputs.push_back(PlayerPresence{near.player, near.position, true});
            if (i == 42) inputs.push_back(near);
            if (i == 60) inputs.push_back(SetGameRule{"randomTickSpeed", 0});
            if (i == 62) inputs.push_back(SetGameRule{"randomTickSpeed", 3});
            state = replay.step(std::move(inputs));
            const auto draws = of_kind(replay.strict->trace(), TraceKind::level_random_draw);
            const bool paused = (i >= 60 && i < 62) || (i >= 35 && i < 42 &&
                b.rules->random_ticks == RandomTickRange::block_ticking_near_player);
            const auto first = std::ranges::count_if(draws, [](const auto& r) {
                return r.key.phase == Phase::random_ticks && r.key.root == 0;
            });
            require(first == (paused ? 0 : 3), "column zero has only the three precipitation checks");
        }
        require(std::ranges::any_of(state.overworld().blocks, [](const auto& entry) {
            const auto s = BlockState::decode(entry.second).value();
            return entry.first.x >= 16 && s.is(BlockType::wheat) && s.level() > 0;
        }), "the crop column actually grew");
    }
}

CIRCUIT_TEST("active columns keep a new leaf tick while the old tick for the same position drains") {
    for (auto version : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(version);
        Replay replay(b);
        auto initial = replay.step({ticket(1, {0, 0}, 1), SetGameRule{"randomTickSpeed", 0}});
        auto& level = initial.level(surface);
        const BlockPos first{15, 1, 0}, second{16, 1, 0};
        const auto leaf = registry_block("oak_leaves", {{"distance", "7"}, {"persistent", "true"}});
        level.blocks = {{{14, 1, 0}, registry_block("oak_log").raw()}, {first, leaf.raw()}, {second, leaf.raw()}};
        for (auto pos : {first, second})
            level.ticks.push_back({TickList::block, {pos, BlockType::other, initial.time + 1, 0, level.next_suborder++}});
        replay.restart(initial);
        const auto next = replay.step();
        const auto executed = of_kind(replay.strict->trace(), TraceKind::tick_executed);
        require(executed.size() == 2 && executed[0].pos == first && executed[1].pos == second, "both old roots ran");
        require(std::ranges::any_of(next.overworld().ticks, [&](const auto& t) {
            return t.tick.pos == second && t.tick.suborder == 2 && t.tick.due == next.time + 1;
        }), "the first root scheduled a new tick for the waiting second root");
        replay.restart(next);
        replay.step();
        const auto resumed = of_kind(replay.strict->trace(), TraceKind::tick_executed);
        require(!resumed.empty() && resumed.front().pos == second, "new root survives restart");
    }
}

CIRCUIT_TEST("active columns keep a waiting observer registered until its own root starts") {
    for (auto version : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(version);
        Replay replay(b);
        auto initial = replay.step({ticket(1, {0, 0}, 1), SetGameRule{"randomTickSpeed", 0}});
        auto& lv = initial.level(surface);
        // The observer at x=15 watches x=16. The first root changes its
        // face before the second root runs. The latter is already waiting.
        for (auto x : {16, 15}) {
            const BlockPos pos{x, 0, 0};
            lv.blocks.emplace_back(pos, blocks::observer(Direction::east).raw());
            lv.ticks.push_back({TickList::block, {pos, BlockType::observer, 2, 0, lv.next_suborder++}});
        }
        replay.restart(initial);
        const auto next = replay.step();
        const auto added = of_kind(replay.strict->trace(), TraceKind::tick_scheduled);
        require(added.size() == 2 && added[0].pos.x == 16 && added[0].key.root == 0 &&
                added[1].pos.x == 15 && added[1].key.root == 1, "only each observer's own root can rearm it");
        require(next.overworld().ticks.size() == 2, "both new ticks pending");
        replay.step();
        replay.step();
    }
}

CIRCUIT_TEST("active columns retain untouched state through quiet ticks and ticket expiry") {
    for (auto version : versions) {
        const auto& b = **BundleRegistry::select_for_simulation(version);
        Replay replay(b);
        const AddTicket temporary{2, {-7, 0}, 0, TicketType::unknown, 31, 6};
        const BlockPos left{-111, 2, 2}, right{1, 2, 2};
        replay.step({ticket(1, {0, 0}, 0), temporary, SetGameRule{"randomTickSpeed", 0}});
        replay.step({place(left, blocks::stone()), place(right, blocks::glass())});
        replay.step();
        const auto quiet = replay.step();
        replay.restart(quiet);
        replay.step({place(right, blocks::stone())});
        replay.step();
        replay.step();
        require(!replay.strict->column({surface, {-7, 0}}), "short-lived ticket expired with no further commands");
        replay.step({place(right, blocks::air())});
        replay.step();
        const auto saved = replay.step();
        require(state_at(saved, left) == blocks::stone() && state_at(saved, right).is_air(), "saved and live payloads");
        replay.restart(saved);
        replay.step({ticket(3, {-7, 0}, 0)});
        replay.step();
        const auto resumed = replay.step();
        require(state_at(resumed, left) == blocks::stone(), "unchanged column restored");
        require(std::ranges::all_of(resumed.overworld().chunks, [](const auto& c) { return !c.resumes; }),
                "resume marker clears without other column work");
    }
}

CIRCUIT_TEST("active columns merge capped tick lists by due priority and global order across sleep and reload") {
    for (auto version : versions) {
        auto b = **BundleRegistry::select_for_simulation(version);
        b.limits.max_scheduled_ticks_per_list = 2;
        Replay replay(b);
        const AddTicket left{1, {0, 0}, 0, TicketType::forced, 31, 0};
        const AddTicket right{2, {6, 0}, 0, TicketType::forced, 31, 0};
        const AddTicket border{3, {6, 0}, 0, TicketType::unknown, 33, 0};
        auto initial = replay.step({left, right, SetGameRule{"randomTickSpeed", 0}});
        auto& lv = initial.level(surface);
        const auto enqueue = [&](TickList list, int x, Tick due, std::int8_t priority) {
            lv.ticks.push_back({list, {{x, 1, 1}, BlockType::other, due, priority, lv.next_suborder++}});
        };
        for (auto list : {TickList::block, TickList::fluid}) {
            enqueue(list, 96, 2, -1);
            enqueue(list, 0, 1, 0);
            enqueue(list, 1, 2, -1);
            enqueue(list, 97, 2, -2);
            enqueue(list, 98, 8, 1);
        }
        std::ranges::reverse(lv.ticks);
        replay.restart(initial);
        auto state = replay.step({RemoveTicket{2}, border});
        auto roots = of_kind(replay.strict->trace(), TraceKind::tick_executed);
        require(roots.size() == 4 && roots[0].pos.x == 0 && roots[1].pos.x == 97 &&
                roots[2].pos.x == 0 && roots[3].pos.x == 97, "independent list caps before ticket changes");
        state = replay.step();
        require(state.overworld().ticks.size() == 4, "a suspended head cannot block a ready column");
        replay.step({RemoveTicket{3}});
        state = replay.step();
        replay.restart(state);
        replay.step({right});
        state = replay.step();
        require(state.overworld().ticks.size() == 4, "reloaded column waits to resume");
        replay.restart(state);
        state = replay.step();
        require(state.overworld().ticks.size() == 2 && state.overworld().ticks[0].tick.due == 9, "overdue first, future shifted");
        require(replay.step().overworld().ticks.empty(), "both queues empty together");
    }
}
} // namespace
