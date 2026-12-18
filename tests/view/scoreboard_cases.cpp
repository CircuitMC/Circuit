// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/scoreboard.hpp"

namespace {
using namespace circuit::server;
using circuit::test::require;
using enum ScoreError;
constexpr ScoreRef left{"Alex", "wins"}, right{"#step", "delta"};

CIRCUIT_TEST("score holder order survives collisions, a wrapping probe run and changes of capacity") {
    Scoreboard board;
    require(board.create("main") && board.create("side"), "two objectives");
    constexpr std::string_view keys[]{"BB", "Aa", "Wrap90", "#slot", "Right", "Left", "AaAa", "BBAa",
                                     "Wrap701", "AaBB", "BBBB", "North", "Wrap713", "South", "West", "East", "Wrap884"};
    using Names = std::vector<std::string>;
    const auto put = [&](std::string_view key) { require(board.set({key, "main"}, 1).has_value(), "insert"); };
    for (int i = 0; i < 12; ++i) put(keys[i]);
    require(board.holders() == Names{"Wrap90", "#slot", "Left", "Right", "Aa", "BB", "North", "BBBB",
                                    "AaBB", "BBAa", "AaAa", "Wrap701"}, "including two pairs with equal string hashes");
    require(board.reset("BB") && board.reset("Wrap90") && board.holders().front() == "Wrap701",
            "close both gaps across the end of the table");
    put("Wrap90");
    put("BB");
    for (int i = 12; i < 17; ++i) put(keys[i]);
    for (int i = 0; i < 32; ++i) put("x" + std::to_string((37 * i) % 101));
    const auto expanded = board.holders();
    require(expanded.size() == 49 && expanded[1] == "x13" && expanded.back() == "x0", "two expansions");
    require(board.set({"AaAa", "side"}, 8) && board.reset("AaAa", "main") && board.holders() == expanded,
            "a holder remains in place until its last record leaves");
    put("AaAa");
    require(board.remove("side") && board.holders() == expanded, "dropping one objective retains shared holders");
    for (int i = 12; i < 17; ++i) require(board.reset(keys[i]).has_value(), "clear expansion keys");
    for (int i = 0; i < 32; ++i) require(board.reset("x" + std::to_string((37 * i) % 101)).has_value(), "remove");
    for (int i = 5; i < 12; ++i) require(board.reset(keys[i]).has_value(), "contract");
    put("#茶");
    put("#火");
    put("#💧");
    require(board.holders() == Names{"Wrap90", "#slot", "Right", "BB", "Aa", "#火", "#茶", "#💧"},
            "contracted order uses UTF-16 units for supplementary characters");
    require(board.remove("main") && board.holders().empty(), "no dangling holder after dropping the final objective");
}

CIRCUIT_TEST("dummy objectives retain absent, zero and hidden scores across shared display slots") {
    Scoreboard board;
    require(board.create("wins") == 1 && board.create("Wins", "Victories") == 2, "case-sensitive IDs");
    require(board.create("wins", "again") == std::unexpected(duplicate_objective), "duplicate");
    require(board.get(left) == std::unexpected(missing_score) && board.size() == 0, "get cannot insert");
    require(board.set(left, 0) == 0 && board.set({"#A", "wins"}, -5) == -5 &&
            board.set({"Alex", "Wins"}, 42) == 42 && board.size() == 3, "three distinct scores");
    require(board.get(left) == 0 && board.get({"#A", "wins"}) == -5, "ordinary and hidden records");
    require(board.display(0, "wins") == 1 && board.display(1, "Wins") == 1 && board.display(18, "wins") == 1,
            "an objective can occupy multiple slots");
    const auto saved = board;
    require(board.display(0, "wins") == std::unexpected(unchanged_slot) &&
            board.display(1, "missing") == std::unexpected(unknown_objective) &&
            board.display(19, "wins") == std::unexpected(invalid_slot) &&
            board.display(2, {}) == std::unexpected(unchanged_slot) && board == saved, "invalid transitions are inert");
    require(board.remove(board.slots()[0]) == 1 && board.slots()[0].empty() && board.slots()[18].empty() &&
            board.slots()[1] == "Wins" && board.size() == 1 && board.get(left) == std::unexpected(unknown_objective),
            "deleting an objective withdraws every display and score only for that objective");
    require(board.create("wins") == 2 && board.get(left) == std::unexpected(missing_score) &&
            board.objectives().at("wins").display == "wins" && !board.objectives().at("wins").hearts, "clean recreation");
}

CIRCUIT_TEST("score arithmetic wraps signed words and uses a floor quotient") {
    Scoreboard board;
    require(board.create("wins") && board.create("delta"), "objectives");
    using enum ScoreOperation;
    struct Row { std::int32_t a, b; ScoreOperation op; std::int32_t expected; };
    constexpr Row rows[]{
        {1, -2, assign, -2}, {INT32_MAX, 1, add, INT32_MIN}, {INT32_MIN, 1, subtract, INT32_MAX},
        {INT32_MAX, INT32_MAX, multiply, 1}, {INT32_MIN, -1, multiply, INT32_MIN},
        {-7, 3, divide, -3}, {7, -3, divide, -3}, {-7, -3, divide, 2}, {-6, 3, divide, -2},
        {INT32_MIN, -1, divide, INT32_MIN}, {INT32_MIN, -1, modulo, 0}, {-7, 3, modulo, 2},
        {7, -3, modulo, -2}, {-7, -3, modulo, -1}, {-6, 3, modulo, 0}, {2, -3, minimum, -3}, {2, -3, maximum, 2}, {-3, 7, swap, 7},
    };
    for (const auto [a, b, op, expected] : rows) {
        require(board.set(left, a) && board.set(right, b), "operands");
        require(board.operate(left, op, right) == expected && board.get(left) == expected &&
                board.get(right) == (op == swap ? a : b) && board.size() == 2, "value and source preservation");
    }
    require(board.set(left, INT32_MAX) && board.add(left, 1) == INT32_MIN && board.add(left, -1) == INT32_MAX,
            "scalar changes wrap too");
    require(board.operate(left, add, left) == -2 && board.operate(left, swap, left) == -2, "self operations");
}

CIRCUIT_TEST("score arithmetic keeps new zero records but preserves values when division fails") {
    Scoreboard board;
    require(board.create("wins") && board.create("delta"), "both objectives");
    for (bool recorded : {false, true}) {
        if (recorded) require(board.set(left, 37) && board.set(right, 0), "tracked operands");
        for (auto op : {ScoreOperation::divide, ScoreOperation::modulo}) {
            if (!recorded) require(board.reset("Alex") && board.reset("#step"), "no prior scores");
            require(board.operate(left, op, right) == std::unexpected(division_by_zero) &&
                    board.get(left) == (recorded ? 37 : 0) && board.get(right) == 0 && board.size() == 2,
                    "both scores remain queryable after arithmetic failure");
        }
        const auto before = board;
        require(board.operate(left, ScoreOperation::swap, {"Bob", "missing"}) == std::unexpected(unknown_objective) &&
                board.operate(left, ScoreOperation::add, {"", "delta"}) == std::unexpected(invalid_name) &&
                board.operate(left, static_cast<ScoreOperation>(255), right) == std::unexpected(syntax) &&
                board == before, "no write on an invalid source or operation");
    }
    require(board.reset("Alex") && board.reset("#step") && board.size() == 0, "remove scores");
    require(board.operate(left, ScoreOperation::add, right) == 0 && board.size() == 2 && board.get(right) == 0,
            "a successful read creates a zero source");
    require(board.reset("#step") && board.set(left, -8) && board.operate(left, ScoreOperation::swap, right) == 0 &&
            board.get(right) == -8 && board.get(left) == 0, "swap with an absent score");
}

CIRCUIT_TEST("score budgets charge distinct pairs before a swap and release deleted holders") {
    Scoreboard board;
    for (std::size_t i = 0; i < Scoreboard::max_objectives; ++i)
        require(board.create(std::to_string(i)).has_value(), "objective budget");
    require(board.create("extra") == std::unexpected(capacity) && board.remove("0") && board.create("0"),
            "objective capacity recovers");
    for (std::size_t i = 1; i < Scoreboard::max_scores; ++i)
        require(board.set({std::to_string(i), "0"}, 0).has_value(), "pair budget");
    constexpr ScoreRef a{"last", "0"}, b{"last", "1"};
    require(board.operate(a, ScoreOperation::swap, b) == std::unexpected(capacity) &&
            board.operate(a, ScoreOperation::divide, b) == std::unexpected(capacity) &&
            board.size() == Scoreboard::max_scores - 1 && !board.get(a) && !board.get(b), "preflight two new records");
    require(board.operate(a, ScoreOperation::add, a) == 0 && board.set(a, 17) == 17 &&
            board.size() == Scoreboard::max_scores, "same key only charges once");
    require(board.operate(a, ScoreOperation::swap, b) == std::unexpected(capacity) &&
            board.get(a) == 17 && !board.get(b), "full scoreboard refuses a one-sided swap");
    require(board.reset("1", "0") && board.operate(a, ScoreOperation::swap, b) == 0 && board.get(b) == 17 &&
            board.reset("last") && board.size() == Scoreboard::max_scores - 2, "partial and full reset free exactly their records");
}
} // namespace
