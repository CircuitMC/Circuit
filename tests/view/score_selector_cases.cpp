// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/score_command.hpp"

namespace {
using namespace circuit::server;
using circuit::test::require;
using M = circuit::contracts::ScoreMutation;

CIRCUIT_TEST("score targets preserve exact selector identity and own their resolved spellings") {
    std::string first = "alice", actor = "Alice", third = "Bob";
    const std::array online{CommandPlayer{{5, 1}, first, {0, 0, 0}, 1},
                            CommandPlayer{{4, 2}, actor, {0, 0, 0}, 0},
                            CommandPlayer{{3, 3}, third, {3, 0, 4}, 3}};
    const ScoreSource src{true, actor, online};
    const auto writes = std::get<ScoreWrites>(
        parse_score_batch("scoreboard players operation @a[gamemode=!creative] S += @p[distance=5] B", src).value());
    const auto get = [&](std::string_view cmd) {
        return std::get<ScoreQuery>(parse_score_batch(cmd, src).value()).holder;
    };
    require(get("scoreboard players get ALICE S") == first && get("scoreboard players get @s S") == actor &&
            get("scoreboard players get @s[name=Alice] S") == actor &&
            get("scoreboard players list @a[name=Bob,limit=1]") == third, "direct and exact selector spelling");
    require(writes.entries.size() == 2 && std::get<M::Operate>(writes.entries[0].write).target.holder() == actor &&
            std::get<M::Operate>(writes.entries[1].write).target.holder() == third, "roster order");
    first.clear();
    actor.clear();
    third.clear();
    require(std::get<M::Operate>(writes.entries[0].write).source.holder() == "Bob" &&
            std::get<M::Operate>(writes.entries[0].write).target.holder() == "Alice" &&
            std::get<M::Operate>(writes.entries[1].write).source.objective() == "B", "queued spellings are owned");
}

CIRCUIT_TEST("score selectors distinguish syntax, missing targets and disallowed origins without fallback") {
    const std::array online{CommandPlayer{{1, 4}, "Alice", {1, 0, 2}, 0}};
    const ScoreSource src{true, "Alice", online};
    const ScoreSource console{true, {}, online};
    require(valid_score_write("scoreboard players reset @a[name=Bob]") &&
            !parse_score_batch("scoreboard players reset @a[name=Bob]", src), "resolve at invocation");
    for (auto text : {"scoreboard players set @r S 1", "scoreboard players set @a[name=Bob,name=Alice] S 1",
                      "scoreboard players operation @a S /= #v S", "scoreboard players operation @a S %= @s S",
                      "scoreboard players operation Alice S /= @a N", "scoreboard players operation Alice S %= @a N",
                      "scoreboard players operation Alice S = @e N",
                      "scoreboard players reset @a[sort=random]", "scoreboard players add @a[limit=-1] S 2",
                      "scoreboard players get @a S", "scoreboard players list @a[name=Alice]"}) {
        require(!parse_score_batch(text, src) && !valid_score_write(text), text);
    }
    constexpr auto everyone = "scoreboard players operation @a S = * N";
    require(valid_score_write(everyone) && !parse_score_batch(everyone, src), "a wildcard needs the known holders");
    require(!parse_score_batch("scoreboard players reset @s", console) &&
            !parse_score_batch("scoreboard players reset @p", console) &&
            !parse_score_batch("scoreboard players reset @a[distance=0..]", console) &&
            !parse_score_batch("scoreboard players reset @p", {true, "Alice", online, false}) &&
            parse_score_batch("scoreboard players reset @a[name=Alice]", console).has_value(), "no invented origin");
    require(parse_score_batch("scoreboard players set @a S 2", {false, "Alice", online}).error() ==
            ScoreError::denied, "permission before expansion");
}

CIRCUIT_TEST("score name expansion bounds all target writes and validates every selected player") {
    const auto expand = [](std::string_view command, std::span<const CommandPlayer> roster) {
        return parse_score_batch(command, {true, {}, roster});
    };
    std::vector<CommandPlayer> roster;
    std::vector<std::string> names;
    names.reserve(max_score_targets + 1);
    for (std::size_t i = 0; i <= max_score_targets; ++i) {
        names.push_back("p" + std::to_string(i));
        roster.push_back({{1, i}, names.back(), {}, 0});
    }
    require(expand("scoreboard players set @a S -1", roster).error() == ScoreError::capacity,
            "reject the whole over-limit command");
    roster.pop_back();
    for (auto command : {"scoreboard players set @a S -1", "scoreboard players remove @a S 4",
                         "scoreboard players reset @a", "scoreboard players reset @a S"}) {
        const auto batch = std::get<ScoreWrites>(expand(command, roster).value());
        require(batch.entries.size() == max_score_targets && batch.entries.back().valid(), "inclusive limit");
        Scoreboard board;
        require(board.create("S") && board.set({roster.back().name, "S"}, 42) &&
                board.apply(batch.entries.back()), "last valid holder");
        const auto value = board.get({roster.back().name, "S"});
        require(std::string_view(command).contains("reset") ? !value :
                value == (std::string_view(command).contains("set") ? -1 : 38), "verb and operand retained");
    }
    roster.back().name = "@broken";
    require(!expand("scoreboard players add @a S 3", roster), "late invalid name fails the whole batch");
}
CIRCUIT_TEST("score operations bound every ordered pair and own the names of both axes") {
    constexpr auto operation = "scoreboard players operation @a T += @a S";
    std::vector<std::string> names;
    std::vector<CommandPlayer> roster;
    names.reserve(65);
    for (std::size_t i = 0; i < 65; ++i) {
        names.push_back("p" + std::to_string(i));
        roster.push_back({{1, i}, names.back(), {}, i == 0 ? 0 : 1});
    }
    const auto select = [&](std::string_view command) { return parse_score_batch(command, {true, {}, roster}); };
    require(valid_score_write(operation) && select(operation).error() == ScoreError::capacity,
            "the product, not only a single axis, is bounded");
    roster.pop_back();
    const auto group = std::get<ScoreWrites>(select(operation).value());
    require(group.entries.size() == max_score_targets && group.sources == 64, "exact pair limit");
    for (auto op : {"=", "+=", "-=", "*=", "<", ">", "><"}) {
        const auto line = std::string("scoreboard players operation @a[gamemode=survival] S ") + op + " @a T";
        const auto row = std::get<ScoreWrites>(select(line).value());
        require(row.entries.size() == 64 && row.sources == 64, line);
    }
    require(!select("scoreboard players operation @a T += @a[name=offline] S") &&
            !select("scoreboard players operation @a T += @p S") &&
            !select("scoreboard players operation @a T += @s S"), "no match and no invented console identity");
    roster.back().name = "not a key";
    require(!select("scoreboard players operation x T = @a S"), "invalid final source rejects all pairs");
    names.clear();
    for (std::size_t i = 0; i < group.entries.size(); ++i) {
        const auto& pair = std::get<M::Operate>(group.entries[i].write);
        require(pair.target.holder() == "p" + std::to_string(i / 64) && pair.target.objective() == "T" &&
                pair.source.holder() == "p" + std::to_string(i % 64) && pair.source.objective() == "S", "exact row order");
    }
}

CIRCUIT_TEST("expanded score operands reserve space for a shared source without double counting aliases") {
    const std::array online{CommandPlayer{{1, 1}, "Alice", {}, 0}, CommandPlayer{{1, 2}, "Bob", {}, 0}};
    const ScoreSource actor{true, "Alice", online};
    const auto group = [&](std::string_view text) {
        return std::get<ScoreWrites>(parse_score_batch(text, actor).value());
    };
    const auto set = group("scoreboard players add @a S 1");
    const auto alias = group("scoreboard players operation @a S += @s S");
    const auto square = group("scoreboard players operation @a S += @a S");
    const auto disjoint = group("scoreboard players operation @a S += @a T");
    const auto extra = group("scoreboard players operation @a S += #third S");
    Scoreboard board;
    require(board.create("S") && !fits_score_group(board, {}, 0) && !fits_score_group(board, set, UINT64_MAX),
            "no overflow in an untrusted count");
    for (std::size_t i = 0; i < Scoreboard::max_scores - 2; ++i)
        require(board.set({std::to_string(i), "S"}, 0).has_value(), "fill to the boundary");
    require(board.create("T") && fits_score_group(board, square, 0) && !fits_score_group(board, disjoint, 0) &&
            !fits_score_group(board, square, 1), "both operand axes reserve each distinct missing key once");
    require(fits_score_group(board, set, 0) && fits_score_group(board, alias, 0) &&
            !fits_score_group(board, extra, 0) && !fits_score_group(board, set, 1), "exact remaining capacity");
    require(board.apply(set.entries[0]) && board.apply(set.entries[1]) && fits_score_group(board, alias, 0) &&
            !fits_score_group(board, extra, 0), "existing keys still fit at the cap");
    require(fits_score_group(board, square, 0) && !fits_score_group(board, disjoint, 0), "overlap at capacity");
    require(fits_score_group(board, group("scoreboard players reset @a"), UINT64_MAX) &&
            fits_score_group(board, group("scoreboard players operation @a[limit=1] S /= #v S"), UINT64_MAX),
            "resets and single-operand errors retain their original execution path");
}

CIRCUIT_TEST("score writes expand ranked groups in selector order after validating both sides") {
    const std::array online{CommandPlayer{{1, 4}, "Alice", {1, 0, 2}, 0},
                            CommandPlayer{{1, 2}, "Bob", {2, 0, 2}, 1},
                            CommandPlayer{{1, 3}, "Carol", {3, 0, 2}, 1}};
    const ScoreSource source{true, "Alice", online};
    const auto group = [&](auto text) { return std::get<ScoreWrites>(parse_score_batch(text, source).value()); };
    const auto add = group("scoreboard players add @a[limit=3] S 2");
    require(add.entries.size() == 3 && std::get<M::Add>(add.entries.front().write).key.holder() == "Bob",
            "a limit of three is valid on a group");
    const auto pairs = group("scoreboard players operation @p[limit=2] S += @e[type=player,sort=furthest,limit=2] T");
    require(pairs.sources == 2 && pairs.entries.size() == 4, "ordered pair count");
    std::size_t i{};
    for (auto target : {"Alice", "Bob"}) {
        for (auto source_name : {"Carol", "Bob"}) {
            const auto& pair = std::get<M::Operate>(pairs.entries.at(i++).write);
            require(pair.target.holder() == target && pair.source.holder() == source_name, "target-major write order");
        }
    }
    const auto denied = parse_score_batch("scoreboard players reset @n[type=player]", {false, "Alice", online});
    require(!denied && denied.error() == ScoreError::denied &&
            !parse_score_batch("scoreboard players get @p[limit=2] S", source) &&
            !parse_score_batch("scoreboard players operation @p[limit=2] S /= @s T", source) &&
            !parse_score_batch("scoreboard players reset @a[x=1]", {true, {}, online}),
            "group syntax does not elevate access, positional authority or arithmetic scope");
}

CIRCUIT_TEST("score filters intersect ranges with online identity and require real score records") {
    const std::array online{CommandPlayer{{1, 4}, "Alice", {0, 0, 0}, 0},
                            CommandPlayer{{1, 2}, "alice", {1, 0, 0}, 1},
                            CommandPlayer{{1, 3}, "Bob", {3, 0, 0}, 1}};
    Scoreboard board;
    require(board.create("wins") && board.create("loss") && board.set({"Alice","wins"}, 0) &&
            board.set({"alice","wins"}, 2) && board.set({"alice","loss"}, -1) &&
            board.set({"Bob","wins"}, 3) && board.set({"Bob","loss"}, 0), "fixture");
    const auto before = board.image();
    const ScoreSource caller{true, "Alice", online, true, {}, &board};
    const auto group = [&](auto text) { return std::get<ScoreWrites>(parse_score_batch(text, caller).value()); };
    const auto names = [&](auto token) { return select_player_names(token, caller.player, online, true, true, {}, &board); };
    using Names = std::vector<std::string_view>;
    require(names("@a[scores={wins=0}]") == Names{"Alice"} && names("@a[scores={loss=0}]") == Names{"Bob"} &&
            names("@a[scores={wins=..2,loss=-1..}]") == Names{"alice"} &&
            names("@p[name=!Alice,scores={wins=2..3,loss=..0},limit=2,sort=furthest]") == Names{"Bob", "alice"} &&
            names("@s[scores={wins=0}]") == Names{"Alice"}, "inclusive tests precede ranking and preserve case");
    require(names("@a[scores={unknown=0}]").empty() && names("@s[scores={loss=..0}]").empty() &&
            !execution_player("@a[scores={wins=0}]", "Alice", online, true, true, {}) &&
            execution_player("@a[scores={unknown=0}]", "Alice", online, true, true, {}, &board).value() == nullptr,
            "a missing record is a non-match, an unavailable board is an error");
    const auto pairs = group("scoreboard players operation @a[scores={loss=..0}] wins += @a[scores={wins=..2}] loss");
    require(pairs.sources == 2 && pairs.entries.size() == 4 &&
            std::get<M::Operate>(pairs.entries[0].write).target.holder() == "alice" &&
            std::get<M::Operate>(pairs.entries[3].write).source.holder() == "alice", "two filtered operands");
    require(resolve_score_holder("@n[type=player,scores={wins=2}]", caller) == "alice" &&
            resolve_score_holder("@a[scores={wins=2}]", caller).empty(), "single-target cardinality is syntactic");
    require(board.image() == before, "no implicit score materialization");
}

CIRCUIT_TEST("invalid score maps fail before a selector or score group can choose a fallback") {
    const std::array online{CommandPlayer{{1, 7}, "Alice", {}, 0}};
    Scoreboard board;
    const ScoreSource src{true, "Alice", online, true, {}, &board};
    for (auto token : {"@a[scores={}]", "@a[scores={S=1},scores={T=1}]", "@a[scores={S=1,S=2}]",
                       "@p[scores={S=1,T}]", "@p[scores={S=1,,T=2}]", "@a[scores={S=1,}]", "@a[scores={=2}]",
                       "@s[scores=S=1]", "@a[scores={{S=1}}]", "@a[scores={S=1]", "@a[scores={S=..}]",
                       "@a[scores={S=1}z]", "@a[scores={S=1..0}]", "@p[scores={S=2147483648}]",
                       "@p[scores={S=-2147483649..}]", "@p[scores={S=0,T=1.0}]", "@p[scores={#=2}]"}) {
        const auto command = std::string("scoreboard players reset ") + token;
        require(!valid_player_selector(token, true) && !valid_score_write(command) &&
                !parse_score_batch(command, src), token);
    }
    require(!parse_score_batch("scoreboard players reset @a[scores={S=0}]", {true, "Alice", online}) &&
            parse_score_batch("scoreboard players reset @a[scores={S=0}]", {false, "Alice", online, true, {}, &board})
                    .error() == ScoreError::denied, "no lookup permission or fallback");
}
} // namespace
