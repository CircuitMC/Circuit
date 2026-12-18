// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/runtime/engine.hpp>

namespace circuit::test {
namespace {
using Write = contracts::BossMutation;
using gameplay::BossBars;
using gameplay::BossError;
using gameplay::BossSnapshot;

CIRCUIT_TEST("boss snapshots retain hidden memberships and excess values across replacement") {
    const std::string id = "local:meter";
    BossBars bars;
    const BossSnapshot empty(bars.image());
    require(empty.empty() && empty == BossSnapshot{} && empty.image().entries.empty(), "canonical empty image");
    require(bars.apply({id, Write::Create{{"Night"}}}) && bars.apply({id, Write::Players{{{1, 2}, {1, 3}}}}) &&
            bars.apply({id, Write::Visible{false}}) && bars.apply({id, Write::Value{250}}), "hidden state");
    const BossSnapshot first(bars.image());
    const auto copy = first;
    const BossSnapshot independent(bars.image());
    require(!first.empty() && first == copy && independent == first && &copy.image() == &first.image() &&
            &independent.image() != &first.image(), "copies share their image and compare by value");
    require(bars.apply({id, Write::Remove{}}) && BossSnapshot(bars.image()).empty(), "remove the last bar");
    require(bars.restore(copy.image()) && bars.memberships() == 2, "restore inactive audiences");
    const auto* saved = bars.find(id);
    require(saved && saved->value == 250 && saved->maximum == 100 && !saved->visible, "retain raw values");
    require(bars.apply({id, Write::Visible{true}}) && BossSnapshot(bars.image()) != first &&
            !copy.image().entries.front().second.visible, "past recipients do not change");
    auto invalid = bars.image();
    invalid.entries.front().second.maximum = 0;
    const BossSnapshot damaged(std::move(invalid));
    require(!damaged.empty() && bars.restore(damaged.image()) == std::unexpected(BossError::invalid_image) &&
            bars.find(id)->visible && bars.find(id)->maximum == 100, "reject corrupt state before replacement");
}

CIRCUIT_TEST("command prefixes retain independent ordered boss and score outcomes") {
    using Score = contracts::ScoreMutation;
    runtime::CommandPrefix prefix{2, 4, {}, {}};
    require(prefix.bossbars.empty() && prefix.scores.empty(), "no outcome for an earlier prefix");
    prefix.bossbars.push_back({10, Write{"local:meter", Write::Create{{"Ready"}}}, {}});
    prefix.scores.push_back({11, Score{Score::Set{{"Alice", "meter"}, 5}}, 5});
    prefix.bossbars.push_back({12, Write{"local:meter", Write::Players{{{7, 8}}}}, {}});
    prefix.bossbars.push_back({13, Write{"local:meter", Write::Value{0}}, std::unexpected(BossError::unchanged)});
    const auto ack = prefix;
    std::get<Write::Players>(prefix.bossbars[1].command.write).members.clear();
    require(ack != prefix && ack.scores == prefix.scores, "boss membership is an owned value");
    prefix = ack;
    prefix.bossbars.back().result.emplace();
    require(prefix != ack && ack.bossbars[0].result && ack.bossbars[1].result &&
            ack.bossbars[2].result == std::unexpected(BossError::unchanged), "failures survive later changes");
    require(ack.bossbars[0].admission < ack.scores.front().admission &&
            ack.scores.front().admission < ack.bossbars[1].admission &&
            ack.bossbars[1].admission < ack.bossbars[2].admission, "ordering survives across outcome kinds");
}
} // namespace
} // namespace circuit::test
