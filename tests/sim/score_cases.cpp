// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/contracts/replay.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>

namespace {
using namespace circuit::test;
using M = ScoreMutation;
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

WorldDump initial() {
    WorldDump state;
    state.entity_namespace = circuit::entity::Uuid{23, 15};
    state.next_entity_id = 1;
    return state;
}

struct Pair {
    const VersionBundle& bundle;
    std::unique_ptr<circuit::runtime::Engine> strict, oracle;
    Admissions admit;

    explicit Pair(std::string_view version) : bundle(**BundleRegistry::select_for_replay(version, portal_rules)) {
        open(initial());
    }

    void open(const WorldDump& from) {
        strict = circuit::runtime::strict_engine_factory()(bundle, 23, {}, &from);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 23, {}, &from);
        require(strict->dump() == oracle->dump() && strict->score_snapshot() == from.scores &&
                oracle->score_snapshot() == from.scores, "restore immutable images");
        require(strict->score_updates().empty() && oracle->score_updates().empty(), "no previous tick on load");
    }

    auto prefix(std::vector<CommandBody> bodies) {
        const auto group = admit(std::move(bodies));
        auto actual = strict->apply_command_prefix(group);
        require(actual == oracle->apply_command_prefix(group), "same prefix and scores");
        return actual;
    }

    WorldDump step(std::vector<CommandBody> bodies = {}) {
        const auto tail = admit(std::move(bodies));
        strict->advance(tail);
        oracle->advance(tail);
        const auto state = strict->dump();
        require(state == oracle->dump() && digest(state) == digest(oracle->dump()), "same world");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events(), "same events");
        require(strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(), "same dirty state");
        require(strict->score_snapshot() == state.scores && oracle->score_snapshot() == state.scores &&
                std::ranges::equal(strict->score_updates(), oracle->score_updates()) &&
                std::ranges::equal(strict->score_releases(), oracle->score_releases()), "same scores");
        return state;
    }
};

CIRCUIT_TEST("a dimension transfer keeps the item UUID score") {
    for (const auto version : versions) {
        Pair sim(version);
        sim.step({ticket(2, {}, 1), SetGameRule{"doTileDrops", 0}});
        const auto start = sim.step({place({0, 64, 0}, registry_block("end_portal")),
                                     SpawnItem{{.5, 64.5, .5}, {}, {items::coal, 2}, 17, 84}});
        const auto uuid = start.overworld().entities.at(0).uuid;
        const auto arrival = sim.step({M{M::Create{"S", ""}}, M{M::Set{{uuid.text(), "S"}, 4}},
                                       place({0, 64, 0}, blocks::air())});
        require(arrival.overworld().entities.empty() && arrival.level(DimensionId::the_end).entities.at(0).uuid == uuid &&
                sim.strict->score_releases().empty() && Scoreboard::restore(arrival.scores.image())->get({uuid.text(), "S"}) == 4,
                "portal contact changes worlds without destroying the owner");
    }
}

CIRCUIT_TEST("entity scores follow destruction order across prefixes, replay and restored histories") {
    for (const auto version : versions) {
        Pair sim(version);
        sim.step({ticket(1, {}, 0)});
        const auto before = sim.step({SpawnItem{{1.5, 48., 1.5}, {}, {items::stone, 1}},
                                      SpawnItem{{8.5, 48., 8.5}, {}, {items::coal, 1}},
                                      SpawnItem{{4.5, 48., 4.5}, {}, {items::stone, 1}}});
        const auto& items = before.overworld().entities;
        require(items.size() == 3, "three distinct targets");
        const auto a = items[0].uuid, b = items[1].uuid;
        const auto first = a.text(), second = b.text();
        const auto left = sim.admit({M{M::Create{"A", ""}}, M{M::Create{"B", ""}},
                                     M{M::Set{{first, "A"}, 0}}, M{M::Set{{first, "B"}, -3}},
                                     M{M::Set{{second, "B"}, 1}}, M{M::Set{{"Cow", "A"}, 9}},
                                     RemoveEntity{items[0].id}, RemoveEntity{items[2].id}});
        const auto right = sim.admit({M{M::Add{{first, "B"}, 6}}, RemoveEntity{items[1].id},
                                      M{M::Add{{second, "B"}, 8}}, RemoveEntity{items[0].id}});
        using Release = circuit::runtime::ScoreRelease;
        const std::vector<Release> expected{{6, a}, {7, b}};
        for (const auto& commands : {left, right}) {
            const auto got = sim.strict->apply_command_prefix(commands);
            require(got == sim.oracle->apply_command_prefix(commands) && got.score_releases.size() == 1,
                    "one scored identity per prefix");
            require(got.score_releases.front() == expected[commands.front().admission == left.front().admission ? 0 : 1],
                    "unscored and missing entities leave no synthetic write");
        }
        const auto state = sim.step();
        const auto board = Scoreboard::restore(state.scores.image()).value();
        require(board.size() == 3 && !board.get({first, "A"}) && board.get({first, "B"}) == 6 &&
                board.get({second, "B"}) == 8 && board.get({"Cow", "A"}) == 9,
                "holders written after a removal start without any prior scores");
        require(std::ranges::equal(sim.strict->score_releases(), expected), "full order at the boundary");
        TickInput input{state.time, left};
        input.commands.insert(input.commands.end(), right.begin(), right.end());
        const auto decoded = decode_tick_input(encode_tick_input(input)).value();
        require(decoded == input, "the log contains ordinary commands only");
        sim.open(before);
        for (const auto* engine : {sim.strict.get(), sim.oracle.get()})
            require(engine->score_releases().empty(), "no borrowed removals after restore");
        for (auto* engine : {sim.strict.get(), sim.oracle.get()}) {
            engine->advance(decoded.commands);
            require(engine->dump() == state && std::ranges::equal(engine->score_releases(), expected),
                    "whole-tick replay preserves prefix ordering");
        }
        sim.open(state);
        require(sim.step().scores == state.scores && sim.strict->score_releases().empty(), "cleanup happens once");
    }
}

CIRCUIT_TEST("removing scored entities without any scoreboard commands publishes changed snapshots") {
    for (const auto version : versions) {
        Pair sim(version);
        sim.step({ticket(1, {}, 0)});
        const auto before = sim.step({SpawnItem{{1.5, 48., 1.5}, {}, {items::stone, 1}},
                                      SpawnItem{{8.5, 48., 8.5}, {}, {items::coal, 1}}});
        const auto& one = before.overworld().entities.at(0);
        const auto& two = before.overworld().entities.at(1);
        const auto held = sim.step({M{M::Create{"A", ""}}, M{M::Set{{one.uuid.text(), "A"}, 3}},
                                   M{M::Set{{two.uuid.text(), "A"}, 1}}});
        const auto gone = sim.step({RemoveEntity{two.id}, RemoveEntity{one.id}});
        const std::vector<circuit::runtime::ScoreRelease> expected{{0, two.uuid}, {0, one.uuid}};
        require(std::ranges::equal(sim.strict->score_releases(), expected) && gone.scores.image().holders.empty() &&
                sim.strict->score_updates().empty() && sim.strict->persistence().world,
                "same-boundary removals have stable order and dirty the global board");
        sim.open(held);
        const auto asleep = sim.step({RemoveTicket{1}});
        require(asleep.scores == held.scores && sim.strict->score_releases().empty(), "unloading keeps scores");
        sim.open(asleep);
        sim.step({ticket(2, {}, 0)});
        const auto returned = sim.step();
        require(returned.scores == held.scores && returned.overworld().entities.size() == 2 &&
                sim.strict->score_releases().empty(), "a changed runtime id still owns the same score");
        const auto& fresh = returned.overworld().entities.front();
        const auto after = sim.step({RemoveEntity{fresh.id}});
        require(after.scores.image().holders.size() == 1 &&
                after.scores.image().holders.front().holder != fresh.uuid.text(), "rekeyed owner cleans exactly its row");
    }
}

CIRCUIT_TEST("global scores keep each prefix, include silent records and complete once") {
    for (auto version : versions) {
        Pair sim(version);
        const auto first = sim.prefix({M{M::Create{"A", "Points"}}, M{M::Display{1, "A"}},
                                       M{M::Set{{"Aa", "A"}, 7}}, M{M::Create{"A", "duplicate"}}});
        require(first.scores.size() == 4 && first.scores[2].result == 7 && first.scores[3].result ==
                std::unexpected(ScoreError::duplicate_objective), "ordered success and failure");
        const auto second = sim.prefix({M{M::Operate{{"BB", "A"}, ScoreOperation::divide, {"zero", "A"}}},
                                        M{M::Set{{"bad", "B"}, 7}}});
        require(second.scores.size() == 2 && second.scores[0].source == 0 &&
                second.scores[0].result == std::unexpected(ScoreError::division_by_zero) &&
                second.scores[1].result == std::unexpected(ScoreError::unknown_objective), "later group only");
        require(sim.strict->time() == 0 && sim.oracle->time() == 0, "no tick boundary");
        for (auto* engine : {sim.strict.get(), sim.oracle.get()}) {
            bool rejected = false;
            try { (void)engine->score_snapshot(); } catch (const std::logic_error&) { rejected = true; }
            require(rejected, "no read through an open prefix");
        }
        const auto state = sim.step({M{M::Operate{{"BB", "A"}, ScoreOperation::swap, {"Aa", "A"}}}});
        const auto all = sim.strict->score_updates();
        require(all.size() == 7 && all.front().admission == first.scores.front().admission &&
                all[4] == second.scores.front() && all.back().source == 0 && all.back().result == 7, "ordered once");
        const auto values = Scoreboard::restore(state.scores.image()).value();
        require(values.size() == 3 && values.get({"Aa", "A"}) == 0 && values.get({"BB", "A"}) == 7 &&
                values.get({"zero", "A"}) == 0 && !values.get({"bad", "B"}), "zero records survive rejected arithmetic");
        require(of_kind(sim.strict->trace(), TraceKind::command_rejected).size() == 3, "three command errors");
        sim.open(state);
        const auto next = sim.step();
        require(sim.strict->score_updates().empty() && next.scores == state.scores, "no repeated updates");
        const auto third = sim.step({M{M::Add{{"BB", "A"}, -7}}, M{M::Reset{"zero", {}}}});
        require(Scoreboard::restore(third.scores.image())->get({"BB", "A"}) == 0 &&
                values.get({"BB", "A"}) == 7, "independent snapshot and current zero");
        const auto empty = sim.step({M{M::Remove{"A"}}});
        require(empty.scores.empty(), "last objective clears all holder state");
        sim.open(empty);
        require(sim.step({M{M::Create{"B", ""}}}).scores.image().capacity == 0, "empty objective after reload");
    }
}

CIRCUIT_TEST("score commands reject malformed batches and incompatible state before committing") {
    for (auto version : versions) {
        for (auto rules : {portal_rules, player_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            for (auto factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
                auto state = initial();
                auto engine = factory(bundle, 23, {}, &state);
                auto before = engine->dump();
                Admissions admit;
                const std::string id = rules == portal_rules ? " " : "A";
                auto writes = admit({SetGameRule{"randomTickSpeed", 0}, M{M::Create{id, id}}});
                bool rejected = false;
                try { engine->advance(writes); } catch (const std::invalid_argument&) { rejected = true; }
                require(rejected && engine->time() == 0 && engine->dump() == before, "no partial tick");
                Scoreboard board;
                require(board.create("A") && board.set({"holder", "A"}, 3), "restorable image");
                auto image = board.image();
                if (rules == portal_rules) image.capacity = 0;
                state.scores = ScoreSnapshot(std::move(image));
                rejected = false;
                try { (void)factory(bundle, 23, {}, &state); } catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "malformed layout or inactive rules");
            }
        }
    }
}
} // namespace
