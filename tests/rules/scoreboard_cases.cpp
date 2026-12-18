// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/score.hpp>
#include <circuit/gameplay/scoreboard.hpp>
#include <limits>

namespace {
using circuit::contracts::ScoreKey;
using circuit::contracts::ScoreOperation;
using circuit::gameplay::Scoreboard;
using circuit::gameplay::ScoreError;
using circuit::test::require;
using M = circuit::contracts::ScoreMutation;

CIRCUIT_TEST("score keys own both names and retain the boundary in equality and ordering") {
    std::string first = "AB", last = "C";
    const ScoreKey a{first, last}, b{"A", "BC"}, c{"AB", "c"};
    first.clear();
    last.clear();
    require(a.valid() && a.holder() == "AB" && a.objective() == "C" && a == ScoreKey{"AB", "C"},
            "borrowed names became owned without delimiters");
    require(a != b && b < a && a < c && ScoreKey{"A", "Z"} < ScoreKey{"AB", "A"},
            "order compares the pair, not the concatenation or prefix length");
    const std::string edge(Scoreboard::max_name_bytes, 'n'), over = edge + 'x';
    require(ScoreKey{edge, edge}.valid() && !ScoreKey{over, edge}.valid() &&
            !ScoreKey{edge, over}.valid(), "each side has its own byte cap");
    require(!ScoreKey{"", "x"}.valid() && !ScoreKey{"a", ""}.valid() && !ScoreKey{"a b", "x"}.valid() &&
            !ScoreKey{std::string_view("a\0b", 3), "x"}.valid(), "no empty fields or embedded separators");
}

CIRCUIT_TEST("score holder cardinality counts distinct retained keys across restores and removals") {
    Scoreboard board;
    require(board.holder_count() == 0 && board.create("A") && board.create("B"), "empty definitions");
    require(board.set({"Alice", "A"}, 0) && board.set({"Alice", "B"}, 1) && board.set({"Bob", "B"}, 2),
            "one shared holder");
    require(board.holder_count() == 2 && board.size() == 3, "count players independently of scores");
    auto copy = Scoreboard::restore(board.image()).value();
    require(copy.holder_count() == 2 && copy.remove("A") && copy.holder_count() == 2 &&
            copy.reset("Bob") && copy.holder_count() == 1 && copy.remove("B") && !copy.holder_count(),
            "last reference removes the holder");
    require(board.holder_count() == 2 && board.reset("Alice") && board.holder_count() == 1 &&
            board.reset("Bob") && board.holder_count() == 0, "shared keys leave exactly once");
}

CIRCUIT_TEST("score mutation shapes reject malformed input before board changes") {
    Scoreboard board;
    require(board.create("n") && board.set({"Alice", "n"}, 5), "initial board");
    const auto prior = board;
    const std::string over(Scoreboard::max_display_bytes + 1, 'a');
    const ScoreKey x{"Alice", "n"}, y{"@s", "n"};
    for (const auto& command : std::vector<M>{
            {M::Create{"bad name", "a"}}, {M::Create{"q", "\xed\xa0\x80"}}, {M::Remove{""}},
            {M::Rename{"n", over}}, {M::Render{"a/b", false}}, {M::Display{19, {}}},
            {M::Display{1, ""}}, {M::Set{y, 0}}, {M::Add{{"Bob", ""}, 2}},
            {M::Reset{"*", {}}}, {M::Reset{"Bob", ""}}, {M::Reset{"\xc2", {}}},
            {M::Operate{y, ScoreOperation::assign, x}}, {M::Operate{x, ScoreOperation::swap, y}},
            {M::Operate{x, static_cast<ScoreOperation>(255), x}}}) {
        require(!command.valid() && board.apply(command) == std::unexpected(ScoreError::syntax) && board == prior,
                "invalid shape with no partial write");
    }
    const M absent{M::Add{{"Alice", "absent"}, 1}};
    require(absent.valid() && board.apply(absent) == std::unexpected(ScoreError::unknown_objective) && board == prior,
            "missing objective is a board error");
}

CIRCUIT_TEST("normalized score mutations retain arithmetic failures in a canonical global image") {
    Scoreboard board;
    const ScoreKey a{"Alice", "alpha"}, b{"#div", "beta"};
    const std::string title(Scoreboard::max_display_bytes, '\0');
    require(board.image() == Scoreboard::Image{} && Scoreboard::restore({}) == board, "empty board");
    require(board.apply({M::Create{"beta", title}}) && board.apply({M::Create{"alpha", "a"}}) &&
            board.apply({M::Rename{"alpha", "报表"}}) && board.apply({M::Render{"alpha", true}}) &&
            board.apply({M::Display{1, "beta"}}) && board.apply({M::Display{18, "alpha"}}), "display state");
    require(board.apply({M::Operate{a, ScoreOperation::divide, b}}) == std::unexpected(ScoreError::division_by_zero) &&
            board.size() == 2, "semantic error after acquiring records");
    const auto state = board.image();
    require(state.objectives[0] == Scoreboard::Image::Definition{"alpha", "报表", true} &&
            state.objectives[1] == Scoreboard::Image::Definition{"beta", title, false} &&
            state.slots == decltype(state.slots){{1,1}, {18,0}}, "sorted definitions and display indices");
    auto restored = Scoreboard::restore(state);
    require(restored && *restored == board && restored->image() == state && restored->get({"Alice", "alpha"}) == 0 &&
            restored->get({"#div", "beta"}) == 0, "keep zero records in both objectives");
    require(restored->apply({M::Set{b, 7}}) == 7 && restored->apply({M::Add{a, -2}}) == -2 &&
            restored->apply({M::Operate{a, ScoreOperation::swap, b}}) == 7 && restored->get({"#div", "beta"}) == -2,
            "write through the restored model");
    require(restored->apply({M::Reset{"Alice", "alpha"}}) && restored->apply({M::Reset{"#div", {}}}) &&
            restored->apply({M::Display{1, {}}}) && restored->apply({M::Remove{"beta"}}) &&
            restored->apply({M::Remove{"alpha"}}) && restored->image() == Scoreboard::Image{},
            "no stale table after all records and definitions leave");
}

CIRCUIT_TEST("restoring a shared score table preserves probes across growth, shrink and later writes") {
    Scoreboard board;
    require(board.create("a") && board.create("b"), "two objectives");
    for (const auto* name : {"Wrap90", "Wrap701", "Aa", "BB"})
        require(board.set({name, "a"}, 1) && board.set({name, "b"}, -1), "collision and wrap");
    const auto check = [&] {
        const auto image = board.image();
        auto restored = Scoreboard::restore(image);
        require(restored && *restored == board && restored->image() == image && restored->holders() == board.holders(),
                "exact table layout returns");
        auto expected = board;
        for (auto* b : {&expected, &*restored}) {
            require(b->reset("Wrap90") && b->reset("Aa", "b") && b->set({"Wrap713", "a"}, 8) &&
                    b->remove("a") && b->set({"Wrap884", "b"}, 7), "probe changes");
        }
        require(*restored == expected && restored->image() == expected.image(), "future writes stay deterministic");
    };
    check();
    for (int i = 0; i < 63; ++i) require(board.set({std::to_string(i), "a"}, i).has_value(), "grow");
    check();
    for (int i = 0; i < 60; ++i) require(board.reset(std::to_string(i)).has_value(), "shrink");
    check();
}

CIRCUIT_TEST("score image rejects malformed, duplicate, missing and unreachable data without repair") {
    Scoreboard b;
    require(b.create("a") && b.create("b") && b.display(0, "b") && b.display(1, "a") &&
            b.set({"Aa", "a"}, 9) && b.set({"BB", "a"}, 8) && b.set({"Aa", "b"}, 0), "image seed");
    const auto original = b.image();
    require(Scoreboard::restore(original) == b && original.holders.size() == 2 &&
            original.holders[0].scores.size() == 2, "the control is valid");
    const auto bad = [&](auto damage) {
        auto copy = original;
        damage(copy);
        require(Scoreboard::restore(copy) == std::unexpected(ScoreError::invalid_image), "reject, never normalize");
    };
    bad([](auto& x) { x.objectives[0].name.clear(); });
    bad([](auto& x) { x.objectives[1].name = "a"; });
    bad([](auto& x) { x.objectives[0].display = "\xc0\x80"; });
    bad([](auto& x) { std::swap(x.objectives[0], x.objectives[1]); });
    bad([](auto& x) { x.objectives.resize(Scoreboard::max_objectives + 1); });
    bad([](auto& x) { x.slots[1].first = 0; });
    bad([](auto& x) { x.slots[1].first = 19; });
    bad([](auto& x) { x.slots[0].second = 2; });
    bad([](auto& x) { std::swap(x.slots[0], x.slots[1]); });
    bad([](auto& x) { x.holders[0].holder = "\xf4\x90\x80\x80"; });
    bad([](auto& x) { x.holders[1].holder = x.holders[0].holder; });
    bad([](auto& x) { x.holders[1].position = x.holders[0].position; });
    bad([](auto& x) { x.holders[1].position = x.capacity; });
    bad([](auto& x) { std::swap(x.holders[0], x.holders[1]); });
    bad([](auto& x) { x.holders[0].scores.clear(); });
    bad([](auto& x) { x.holders[0].scores[1].first = 0; });
    bad([](auto& x) { x.holders[0].scores[1].first = 2; });
    bad([](auto& x) { std::ranges::reverse(x.holders[0].scores); });
    bad([](auto& x) { x.holders.erase(x.holders.begin()); }); // hole before the colliding second key
    bad([](auto& x) { x.holders.clear(); });
    bad([](auto& x) { x.holders.resize(17); });
    for (std::uint32_t n : {0u, 1u, 16u, 31u, 33u, 64u, 1u << 31, UINT32_MAX})
        bad([n](auto& x) { x.capacity = n; });
}
} // namespace
