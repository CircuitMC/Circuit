// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../oracle/oracle_engine.hpp"
#include "memory_fs.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/storage/world_directory.hpp>

namespace {
using namespace circuit::test;
namespace storage = circuit::storage;
namespace runtime = circuit::runtime;
using M = BossMutation;
const auto current = std::string(portal_rules);

CIRCUIT_TEST("historical worlds reject boss bar mutations before appending any companion scoreboard inputs") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        for (bool legacy : {false, true}) {
            const auto rules = std::string(legacy ? player_rules : portal_rules);
            storage::Checkpoint initial{id, rules, 23, {}, {}};
            initial.state.entity_namespace = circuit::entity::Uuid{41, 2};
            initial.state.next_entity_id = 1;
            MemoryFilesystem fs;
            storage::WorldDirectory writer(fs, "/private", id, rules, initial.state.entity_namespace);
            writer.checkpoint_columns(initial).value();
            const auto writes = fs.writes();
            const auto input = TickInput{
                1, Admissions{}({SetGameRule{"randomTickSpeed", 0}, M{legacy ? "x:t" : "bad", M::Create{{"Z"}}},
                                 ScoreMutation{ScoreMutation::Create{"A", "Score"}}})};
            require(!writer.append(input, true) && writer.last_tick() == 0 && fs.writes() == writes,
                    "no partial append");
        }
    }
}

CIRCUIT_TEST("ordinary and interrupted column journals replay mixed score and boss prefixes exactly once") {
    using Mode = storage::WalMode;
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        storage::Checkpoint initial{id, current, 23, {}, {}};
        initial.state.entity_namespace = circuit::entity::Uuid{41, 2};
        initial.state.next_entity_id = 1;
        Admissions admit;
        const TickInput first{1,
                              admit({M{"a:b", M::Create{{"Bar", "red", 5, 4}}},
                                     ScoreMutation{ScoreMutation::Create{"A", "Score"}}, M{"a:b", M::Maximum{30}}})};
        const TickInput second{
            1, admit({M{"a:b", M::Players{{{1, 3}, {2, 1}}}}, M{"a:b", M::Visible{false}}, M{"a:b", M::Value{79}},
                      ScoreMutation{ScoreMutation::Set{{"offline", "A"}, 0}}, M{"a:b", M::Value{79}}})};
        auto merged = first;
        merged.commands.insert(merged.commands.end(), second.commands.begin(), second.commands.end());
        auto expected = runtime::strict_engine_factory()(bundle, 23, {}, &initial.state);
        auto a = expected->apply_command_prefix(first.commands);
        auto b = expected->apply_command_prefix(second.commands);
        require(a.bossbars.size() == 2 && b.bossbars.size() == 4 && a.scores.size() == 1 && b.scores.size() == 1 &&
                    b.bossbars.back().result == std::unexpected(BossError::unchanged),
                "split outcomes");
        expected->advance({});
        const auto complete = expected->dump();
        for (auto group : {0, 1, 2}) {
            const auto mode = group ? Mode::prefixes : Mode::ordinary;
            const auto owner = [&](MemoryFilesystem& fs) {
                return storage::WorldDirectory(fs, "/bars", id, current, initial.state.entity_namespace, mode);
            };
            MemoryFilesystem disk;
            {
                auto writer = owner(disk);
                writer.checkpoint_columns(initial).value();
                if (group) {
                    writer.checkpoint_with_prefix(initial, first).value();
                    writer.append_prefix(second).value();
                    require(writer.last_tick() == 0 && !writer.checkpoint_columns(initial), "not a completed world");
                    if (group == 1)
                        writer.append({1, {}}, true).value();
                } else
                    writer.append(merged, true).value();
            }
            auto crashed = disk.crashed();
            {
                auto reader = owner(crashed);
                auto rec = reader.recover().value().value();
                require(rec.checkpoint == initial && rec.inputs == std::vector{merged} &&
                            rec.notes.empty() == (group != 2),
                        "one ordered replay and an interrupted prefix note");
                for (auto make : {runtime::strict_engine_factory(), runtime::server_engine_factory(),
                                  circuit::oracle::oracle_engine_factory()}) {
                    auto engine = make(bundle, 23, {}, &rec.checkpoint.state);
                    require(engine->boss_updates().empty(), "no stale notifications at cold load");
                    engine->advance(rec.inputs.front().commands);
                    require(engine->dump() == complete && engine->boss_snapshot() == complete.bossbars &&
                                engine->score_snapshot() == complete.scores &&
                                std::ranges::equal(engine->boss_updates(), expected->boss_updates()),
                            "identical recovery");
                }
                auto saved = initial;
                saved.state = complete;
                reader.checkpoint_columns(saved).value();
            }
            auto cold = crashed.crashed();
            const auto recovered = owner(cold).recover().value().value();
            require(recovered.inputs.empty() && recovered.notes.empty() && recovered.checkpoint.state == complete,
                    "superseded journal and retained both images");
        }
    }
}
} // namespace
