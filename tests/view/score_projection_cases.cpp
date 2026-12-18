// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/score_projection.hpp"

namespace {
using namespace circuit::server;
using circuit::test::require;
using M = circuit::contracts::ScoreMutation;
using Frames = std::vector<circuit::protocol::Bytes>;

CIRCUIT_TEST("score presentation retains silent records and orders changed values before a reconnect") {
    for (auto protocol : {769, 772}) {
        ScoreWire wire(protocol);
        Scoreboard board;
        ScoreProjection projection(protocol, {});
        std::uint64_t admission{};
        const auto commit = [&](M write) {
            ScoreProjection::Update update{++admission, write, board.apply(write)};
            if (const auto* op = std::get_if<M::Operate>(&write.write)) {
                const auto& key = op->source;
                if (const auto value = board.get({key.holder(), key.objective()})) update.source = *value;
            }
            Frames packets;
            projection.commit(update, [&](auto bytes) { packets.push_back(std::move(bytes)); });
            require(projection.board().image() == board.image() && projection.join() == wire.snapshot(board),
                    "same complete projection at this boundary");
            return packets;
        };
        require(commit({M::Create{"A", "one"}}).empty() && commit({M::Create{"B", "two"}}).empty() &&
                commit({M::Set{{"alice", "A"}, 12}}).empty(), "hidden writes");
        const auto first = commit({M::Display{0, "A"}});
        require(first == wire.snapshot(board), "one visible objective");
        require(commit({M::Display{1, "A"}}) == Frames{wire.display(1, "A")}, "share a display");
        require(commit({M::Display{2, "B"}}) == Frames{wire.objective(board, "B"), wire.display(2, "B")}, "show second");
        require(commit({M::Display{1, "B"}}) == Frames{wire.display(1, "B"), wire.display(1, "B")}, "two notifications");
        require(commit({M::Operate{{"fresh", "A"}, ScoreOperation::divide, {"other", "B"}}}).empty(),
                "no score change when dividing by a new zero");
        require(commit({M::Operate{{"alice", "A"}, ScoreOperation::add, {"new", "B"}}}).empty(),
                "reading a new source does not send a score");
        require(commit({M::Operate{{"alice", "A"}, ScoreOperation::swap, {"other", "B"}}}) ==
                Frames{wire.score({"alice", "A"}, 0), wire.score({"other", "B"}, 12)}, "target before source");
        require(commit({M::Set{{"alice", "A"}, 0}}).empty(), "known zero unchanged");
        require(commit({M::Operate{{"other", "B"}, ScoreOperation::add, {"other", "B"}}}) ==
                Frames{wire.score({"other", "B"}, 24)}, "one update when source aliases target");
        require(commit({M::Set{{"alice", "B"}, -3}}).size() == 1, "second score");
        require(commit({M::Reset{"alice", "A"}}) == Frames{wire.reset("alice", "A")} &&
                commit({M::Reset{"alice", "B"}}) == Frames{wire.reset("alice", {})} &&
                commit({M::Reset{"alice", {}}}).empty(), "one score, final score and missing holder");
        const auto restored = ScoreProjection(protocol, board.image());
        require(restored.join() == projection.join(), "new viewer gets all scores including silent ones");
        require(commit({M::Display{2, {}}}) == Frames{wire.display(2, {})} &&
                commit({M::Display{1, {}}}) == Frames{wire.remove("B")}, "unbind one or the last slot");
        require(commit({M::Remove{"B"}}).empty() && commit({M::Remove{"A"}}) == Frames{wire.remove("A")},
                "withdraw only visible definitions");
    }
}

CIRCUIT_TEST("score projection rejects conflicting values before publication") {
    ScoreProjection projection(772, {});
    const auto reject = [&](ScoreProjection::Update update) {
        bool sent{}, failed{};
        try { projection.commit(update, [&](auto) { sent = true; }); }
        catch (const std::logic_error&) { failed = true; }
        require(failed && !sent && projection.board().objectives().empty(), "no publication");
    };
    reject({0, M{M::Create{"a", "a"}}, 1});
    reject({1, M{M::Create{"a", "a"}}, 1, 0});
    reject({1, M{M::Set{{"x", "a"}, 2}}, 3});
    reject({1, M{M::Operate{{"x", "a"}, ScoreOperation::swap, {"y", "a"}}}, 1});
    reject({1, M{M::Display{255, "a"}}, 0});
}
} // namespace
