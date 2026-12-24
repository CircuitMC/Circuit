// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/score_command.hpp"

namespace {
using namespace circuit::server;
using circuit::test::require;
constexpr ScoreSource local{true, "Alice"};

CIRCUIT_TEST("score commands preserve literal display components and list real and virtual holders once") {
    Scoreboard board;
    const auto run = [&](std::string_view command) { return run_score_command(board, command, local).value(); };
    require(run(R"(scoreboard objectives add a dummy "A  big \"win\"")").result == 1 &&
            run(R"(scoreboard objectives add b dummy {"text":"赛场"})").result == 2, "two dummy objectives");
    require(board.objectives().at("a").display == "A  big \"win\"" && board.objectives().at("b").display == "赛场",
            "preserve spaces and escapes");
    require(run("scoreboard objectives list").names == std::vector<std::string>{"a", "b"}, "ordered objective names");
    run(R"(scoreboard objectives modify a displayname {"text": "Level  2"})");
    run("scoreboard objectives modify a rendertype hearts");
    require(board.objectives().at("a").display == "Level  2" && board.objectives().at("a").hearts, "update presentation");
    run("scoreboard objectives modify a rendertype integer");
    require(!board.objectives().at("a").hearts, "integer presentation");
    require(run("scoreboard players set @s a -4").result == -4 && run("scoreboard players add Alice a 8").result == 4 &&
            run("scoreboard players remove Alice a 7").result == -3 &&
            run("scoreboard players get @s a").result == -3, "self and direct score holder share the same record");
    run("scoreboard players set #internal a 7");
    run("scoreboard players add @s b 0");
    run("scoreboard players set Offline b 8");
    const auto listed = run("scoreboard players list");
    require(listed.result == 3 && listed.names == std::vector<std::string>{"#internal", "Alice", "Offline"},
            "count each holder once even when playing offline");
    const auto player = run("scoreboard players list Alice");
    require(player.result == 2 && player.scores == decltype(player.scores){{"a", -3}, {"b", 0}},
            "zero is included in the list");
    run("scoreboard players reset @s a");
    require(run("scoreboard players list @s").result == 1 && board.get({"Alice", "b"}) == 0, "one reset");
    run("scoreboard players reset Alice");
    require(run("scoreboard players list Alice").result == 0 && board.size() == 2 &&
            run("scoreboard objectives remove b").result == 1 && board.size() == 1, "reset all and drop objective");
    require(player.scores.back().first == "b", "an earlier report owns its strings");
}

CIRCUIT_TEST("direct score holders use the admitted spelling and retain offline case") {
    Scoreboard board;
    const std::array online{
        CommandPlayer{{1,2}, "alice", {}, 1},
        CommandPlayer{{8,9}, "bob", {}, 0},
        CommandPlayer{{2,3}, "Bob", {}, 0}
    };
    const ScoreSource source{true, "alice", online};
    require(board.create("n") && run_score_command(board, "scoreboard players set Bob n 11", source) &&
            run_score_command(board, "scoreboard players add BOB n 2", source) && board.get({"bob", "n"}) == 13 &&
            !board.get({"Bob", "n"}), "the first admission supplies the canonical holder name");
    require(run_score_command(board, "scoreboard players set Bob n 4", {true}) &&
            board.get({"Bob", "n"}) == 4 && board.get({"bob", "n"}) == 13, "offline names stay distinct");
    require(run_score_command(board, "scoreboard players operation @s n = Bob n", source) &&
            board.get({"alice", "n"}) == 13, "operation source uses the same player lookup");
    require(run_score_command(board, "scoreboard players operation Missing n /= Divisor n", source) ==
            std::unexpected(ScoreError::division_by_zero) &&
            run_score_command(board, "scoreboard players get Missing n", source)->result == 0 &&
            run_score_command(board, "scoreboard players get Divisor n", source)->result == 0,
            "both new zero records survive the arithmetic error");
}

CIRCUIT_TEST("score command binary operators consume exactly one source and one target") {
    Scoreboard board;
    require(board.create("n") && board.create("step"), "objectives");
    struct Row { std::string_view token; int result; };
    constexpr Row rows[]{{"=", 3}, {"+=", -4}, {"-=", -10}, {"*=", -21}, {"/=", -3}, {"%=", 2},
                         {"<", -7}, {">", 3}, {"><", 3}};
    for (auto [token, expected] : rows) {
        require(board.set({"Alice", "n"}, -7) && board.set({"#math", "step"}, 3), "operands");
        const auto cmd = std::format("scoreboard players operation @s n {} #math step", token);
        const auto result = run_score_command(board, cmd, local);
        require(result && result->result == expected && board.get({"Alice", "n"}) == expected &&
                board.get({"#math", "step"}) == (token == "><" ? -7 : 3), cmd);
    }
}

CIRCUIT_TEST("score commands cover list, below name and every sidebar display slot") {
    Scoreboard board;
    require(board.create("one") && board.create("two"), "objectives");
    constexpr std::string_view names[]{"list", "sidebar", "below_name", "sidebar.team.black", "sidebar.team.dark_blue",
        "sidebar.team.dark_green", "sidebar.team.dark_aqua", "sidebar.team.dark_red", "sidebar.team.dark_purple",
        "sidebar.team.gold", "sidebar.team.gray", "sidebar.team.dark_gray", "sidebar.team.blue", "sidebar.team.green",
        "sidebar.team.aqua", "sidebar.team.red", "sidebar.team.light_purple", "sidebar.team.yellow", "sidebar.team.white"};
    for (std::size_t i = 0; i < std::size(names); ++i) {
        const auto command = std::format("scoreboard objectives setdisplay {}", names[i]);
        require(run_score_command(board, command + " one", local) && board.slots()[i] == "one", "bind");
        require(run_score_command(board, command + " two", local) && board.slots()[i] == "two", "replace");
        require(run_score_command(board, command, local) && board.slots()[i].empty(), "clear");
    }
}

CIRCUIT_TEST("denied, malformed and unsupported scoreboard inputs leave the whole board unchanged") {
    Scoreboard board;
    require(board.create("n") && board.display(1, "n") && board.set({"Alice", "n"}, 12), "initial state");
    const auto before = board;
    require(run_score_command(board, "scoreboard players set @s n 0", {false, "Alice"}) ==
            std::unexpected(ScoreError::denied) && board == before, "no permission");
    require(!run_score_command(board, "scoreboard players reset @s", {true, {}}) && board == before,
            "no fallback when self is missing");
    for (auto text : {
            "", "scoreboard", "scoreboard players", "scoreboards players reset Alice", "/scoreboard objectives list",
            "scoreboard objectives add n dummy", "scoreboard objectives add wrong triggerextra", "scoreboard objectives add a/b dummy",
            "scoreboard objectives list x", "scoreboard objectives remove n extra", "scoreboard objectives setdisplay sidebar n",
            "scoreboard objectives setdisplay belowname n", "scoreboard objectives setdisplay sidebar.team.none n",
            "scoreboard objectives setdisplay list missing", "scoreboard objectives setdisplay list n extra",
            "scoreboard objectives modify n rendertype hearts extra", "scoreboard objectives modify n numberformat blank extra",
            R"(scoreboard objectives add x dummy {"text":"styled","bold":"yes"})",
            R"(scoreboard objectives add x dummy {"text":"first","text":"second"})",
            R"(scoreboard objectives modify n displayname "ok" trailing)", R"(scoreboard objectives modify n displayname 0)",
            "scoreboard players set Alice n 2147483648", "scoreboard players set Alice n -2147483649",
            "scoreboard players set Alice n -", "scoreboard players set Alice n 1e4", "scoreboard players add Alice n -1",
            "scoreboard players set Alice n 1 2", "scoreboard players remove Alice n -1", "scoreboard players get Nobody n",
            "scoreboard players reset Alice n extra", "scoreboard players list Alice n", "scoreboard players enable Alice n",
            "scoreboard players operation Alice n /=", "scoreboard players operation Alice n = @a n",
            "scoreboard players operation Alice n /= Missing n extra", "scoreboard players operation Alice n + Bob n",
            "scoreboard players operation Alice n >< Bob n extra", "scoreboard players operation Alice n += Bob absent",
            "scoreboard players reset *", "scoreboard players reset @a", "scoreboard players reset @s[name=Alice]",
            "scoreboard players reset Alice\nscoreboard players set Alice n 1", "scoreboard players reset \xff"})
        require(!run_score_command(board, text, local) && board == before, text);
    const std::string max(Scoreboard::max_name_bytes, 'a'), long_name = max + 'b';
    require(!run_score_command(board, "scoreboard objectives add " + long_name + " dummy", local) &&
            !run_score_command(board, "scoreboard players set " + long_name + " n 0", local) &&
            !run_score_command(board, "scoreboard players set Alice n " + std::string(1024, '0'), local) &&
            !board.rename("n", std::string(Scoreboard::max_display_bytes + 1, 'x')) && board == before,
            "name, component and command budgets");
    require(run_score_command(board, "scoreboard objectives add " + max + " dummy", local) &&
            run_score_command(board, "scoreboard players set " + max + " n -2147483648", local) &&
            board.get({max, "n"}) == INT32_MIN, "inclusive name and score limits");
}
} // namespace
