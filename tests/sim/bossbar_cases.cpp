// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
using Bar = BossMutation;

WorldDump start() {
    WorldDump initial;
    initial.entity_namespace = circuit::entity::Uuid{31, 15};
    initial.next_entity_id = 1;
    return initial;
}

CIRCUIT_TEST("boss bar prefixes emit each outcome once in admission order alongside scoreboard and tail writes") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto initial = start();
        auto strict = circuit::runtime::strict_engine_factory()(bundle, 31, {}, &initial);
        auto oracle = circuit::oracle::oracle_engine_factory()(bundle, 31, {}, &initial);
        auto direct = circuit::runtime::strict_engine_factory()(bundle, 31, {}, &initial);
        std::vector<Command> all;
        Admissions admit;
        const auto group = [&](std::vector<CommandBody> next) {
            auto commands = admit(std::move(next));
            all.insert(all.end(), commands.begin(), commands.end());
            return commands;
        };
        const auto prefix = [&](std::vector<CommandBody> next) {
            const auto commands = group(std::move(next));
            const auto actual = strict->apply_command_prefix(commands);
            require(actual == oracle->apply_command_prefix(commands), "all receipts agree");
            return actual;
        };
        const auto first = prefix({Bar{"x:bar", Bar::Create{{"time", "red", 3, 1}}},
                                   ScoreMutation{ScoreMutation::Create{"A", "count"}},
                                   Bar{"x:bar", Bar::Create{{"duplicate"}}},
                                   Bar{"x:bar", Bar::Value{97}}});
        require(first.bossbars.size() == 3 && first.bossbars.front().admission == 1 &&
                first.scores.size() == 1 && first.scores.front().admission == 2 &&
                first.bossbars[1].admission == 3 && first.bossbars[1].result == std::unexpected(BossError::duplicate) &&
                first.bossbars.back().admission == 4 && first.bossbars.back().result, "preserve mixed roots");
        const auto second = prefix({Bar{"x:bar", Bar::Value{97}},
                                    Bar{"x:bar", Bar::Players{{{0, 2}, {1, 1}}}},
                                    Bar{"x:bar", Bar::Maximum{1}}});
        require(second.scores.empty() && second.bossbars.size() == 3 &&
                second.bossbars[0].result == std::unexpected(BossError::unchanged) &&
                second.bossbars[1].admission == 6 && second.bossbars[1].result, "only new outcomes");
        for (auto* engine : {strict.get(), oracle.get()}) {
            bool denied = false;
            try { (void)engine->boss_snapshot(); } catch (const std::logic_error&) { denied = true; }
            require(denied && !engine->time(), "no uncommitted snapshot");
            denied = false;
            try { (void)engine->boss_updates(); } catch (const std::logic_error&) { denied = true; }
            require(denied, "no access to accumulated receipts during a prefix");
        }
        const auto tail = group({Bar{"x:bar", Bar::Visible{false}}, Bar{"x:gone", Bar::Remove{}}});
        strict->advance(tail);
        oracle->advance(tail);
        direct->advance(all);
        const auto saved = strict->dump();
        for (auto* engine : {oracle.get(), direct.get()}) {
            require(saved == engine->dump() && digest(saved) == digest(engine->dump()) &&
                    strict->events() == engine->events() && strict->trace() == engine->trace() &&
                    strict->changes() == engine->changes() && strict->persistence() == engine->persistence(),
                    "split and replayed worlds match the reference");
            require(strict->boss_snapshot() == engine->boss_snapshot() &&
                    std::ranges::equal(strict->boss_updates(), engine->boss_updates()), "same ordered updates");
        }
        const auto delivered = strict->boss_updates();
        require(delivered.size() == 8 && delivered[3] == second.bossbars.front() &&
                delivered.back().admission == 9 && delivered.back().result == std::unexpected(BossError::missing) &&
                of_kind(strict->trace(), TraceKind::command_rejected).size() == 3, "one set of closed outcomes");
        require(!saved.scores.empty() && saved.bossbars.image().entries.size() == 1, "global projections");
        const auto& bar = saved.bossbars.image().entries.front().second;
        require(!bar.visible && bar.value == 97 && bar.maximum == 1 && bar.players.size() == 2 && bar.name.text == "time",
                "hidden values and offline memberships remain intact");
        const auto remove = admit({Bar{"x:bar", Bar::Remove{}}});
        for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            auto restored = factory(bundle, 31, {}, &saved);
            require(restored->boss_updates().empty() && restored->boss_snapshot() == saved.bossbars, "restore without events");
            restored->advance({});
            require(restored->boss_updates().empty() && restored->boss_snapshot() == saved.bossbars, "no delayed repeats");
            restored->advance(remove);
            require(restored->boss_updates().size() == 1 && restored->boss_updates().front().result &&
                    restored->boss_snapshot().empty() && restored->score_snapshot() == saved.scores, "independent removal");
        }
    }
}

CIRCUIT_TEST("inactive and malformed global bars cannot enter either engine or open a partial command prefix") {
    for (auto id : {"java-1.21.4", "java-1.21.8"})
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(id, rules);
            for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                auto initial = start();
                auto engine = factory(bundle, 31, {}, &initial);
                const auto before = engine->dump();
                const auto input = Admissions{}({SetGameRule{"randomTickSpeed", 0},
                    Bar{rules == portal_rules ? "INVALID" : "x:bar", Bar::Create{{"known"}}}});
                bool denied = false;
                try { (void)engine->apply_command_prefix(input); } catch (const std::invalid_argument&) { denied = true; }
                require(denied && !engine->time() && engine->dump() == before && engine->boss_updates().empty(),
                        "reject before first command");
                BossBar bar;
                bar.name.text = "known";
                if (rules == portal_rules) bar.players = {{0, 4}, {0, 4}};
                initial.bossbars = BossSnapshot({{{"x:bar", bar}}});
                denied = false;
                try { (void)factory(bundle, 31, {}, &initial); } catch (const std::invalid_argument&) { denied = true; }
                require(denied, "reject invalid or inactive persisted state");
            }
        }
}
} // namespace
