// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/score_command.hpp"

namespace {
using namespace circuit::server;
using circuit::test::require;
using M = circuit::contracts::ScoreMutation;

CIRCUIT_TEST("score admission owns spelling and reads only the chosen committed state") {
    const auto read = [](const auto& text) {
        std::string actor = "Alice";
        std::string other = "bob";
        const std::array roster{CommandPlayer{{3, 4}, other, {}, 0}};
        return parse_score_command(text, {true, actor, roster}).value();
    };
    const auto create = std::get<M>(read(R"(scoreboard objectives add S dummy "two  words")"));
    const auto set = std::get<M>(read("scoreboard players set BOB S 5"));
    const auto swap = std::get<M>(read("scoreboard players operation @s S >< Bob S"));
    const auto get = std::get<ScoreQuery>(read("scoreboard players get bob S"));
    require(std::get<M::Operate>(swap.write).target.holder() == "Alice" &&
            std::get<M::Operate>(swap.write).source.holder() == "bob", "both names outlive admission");
    Scoreboard board;
    require(!score_query(board, get) && board.apply(create) && !score_query(board, get),
            "deferred objective and score lookup");
    require(board.objectives().at("S").display == "two  words" &&
            board.apply(set) == 5 && score_query(board, get)->result == 5, "value at first boundary");
    require(board.apply(swap) == 5 && score_query(board, get)->result == 0, "value after swap");
    const auto remove = std::get<M>(read("scoreboard players remove Alice S 7"));
    require(std::get<M::Add>(remove.write).delta == -7, "resolved negative delta");
}

CIRCUIT_TEST("score admission rejects malformed operands without requiring a world") {
    require(parse_score_command("?", {false}).error() == ScoreError::denied, "authorization first");
    for (auto input : {"scoreboard players operation @s a >< * b", "scoreboard players get Alice /",
                       "scoreboard players reset Alice bad:name", "scoreboard players operation @s a = @r b",
                       "scoreboard objectives setdisplay sidebar !", "scoreboard players operation @s a = bob z x"})
        require(!parse_score_command(input, {true, "Alice"}), input);
    require(!parse_score_command("scoreboard players list @s", {true}), "console has no self");
    auto offline = parse_score_command("scoreboard players set Bob S 0", {true}).value();
    require(std::get<M::Set>(std::get<M>(offline).write).key.holder() == "Bob", "exact offline spelling");
}
} // namespace
