// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/server/functions.hpp"
#include <array>
#include <limits>

namespace circuit::test::avatar {
namespace {
using Reply = server::CommandReport::Reply;

CIRCUIT_TEST("score guards use signed inclusive ranges and never create records for either operand") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        server::Scoreboard board;
        require(board.create("A") && board.create("B") && board.set({"Alice", "A"}, INT32_MIN) &&
                board.set({"bob", "B"}, INT32_MAX) && board.set({"#n", "A"}, -7), "initial scores");
        const std::array online{server::CommandPlayer{{1, 2}, "bob", {}, 0}};
        const auto initial = board.image();
        const std::map<std::string, std::int32_t> rules;
        const server::CommandSource source{{}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                           &board, {true, "Alice", online}};
        const auto evaluate = [&](std::string_view suffix, bool yes) {
            for (auto mode : {"if", "unless"}) {
                const auto text = std::string("execute ") + mode + " score " + std::string(suffix);
                const auto report = functions.execute(text, source, h.queue);
                const bool expected = yes == (std::string_view(mode) == "if");
                require(report && report->reply == (expected ? Reply::passed : Reply::failed) &&
                        !report->admissions && report->steps == 1 && report->skipped == 0, text);
            }
        };
        for (auto test : {"@s A matches -2147483648", "@s A matches ..-2147483648", "BOB B matches 2147483647..",
                          "#n A matches -7..-7", "#n A matches -8..-3", "BOB B >= @s A", "bob B > #n A",
                          "@s A < #n A", "Alice A <= @s A", "@s A = Alice A"}) evaluate(test, true);
        for (auto test : {"@s A matches 0..", "bob B matches ..2147483646", "#n A matches -6",
                          "nobody A matches 0", "nobody A = nobody B", "Alice A = bob B", "BOB B <= Alice A",
                          "Alice A >= #n A", "Alice A > @s A", "bob B < BOB B"}) evaluate(test, false);
        require(!h.queue.size() && board.image() == initial && board.size() == 3, "comparisons are pure");
    }
}

CIRCUIT_TEST("score predicates reject malformed ranges and inaccessible or unpublished state atomically") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        const std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        require(board.create("S") && board.set({"Alice", "S"}, 3), "initial record");
        server::CommandSource source{{}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice"}};
        const auto reject = [&](std::string_view text) {
            const auto size = h.queue.size();
            const auto next = h.queue.next_admission();
            require(!functions.execute(text, source, h.queue) && size == h.queue.size() && next == h.queue.next_admission(), text);
        };
        for (auto word : {"..", ".0", "1...2", "-1..-2", "3.0", "+5", "2147483648", "..-2147483649",
                          "x", "1..1x", "1...1", "0..2..3"})
            reject(std::string("execute if score @s S matches ") + word);
        for (auto text : {"execute if score @s S matches", "execute if score @s S == @s S",
                          "execute if score @s S >= @s", "execute if score @s S > * S", "execute if score @a S matches 3",
                          "execute unless score Bob S = @s typo", "execute unless score @s typo matches 1",
                          "execute if score @s S matches 4 run setblock ~ ~ ~ no_such_block",
                          "execute if score @s S matches 4 unless score @s S matches .."}) reject(text);
        constexpr auto cmd = "execute if score @s S matches 3 run setblock 1 2 3 stone";
        source.sender.allowed = false;
        reject(cmd);
        source.sender.allowed = true;
        source.scores = nullptr;
        reject(cmd);
        source.scores = &board;
        source.pending_scores = true;
        reject(cmd);
        source.pending_scores = false;
        h.queue.admit(ScoreMutation{ScoreMutation::Set{{"Alice", "S"}, 8}}).value();
        reject(cmd);
        h.queue.drain();
        h.queue.admit(PlayerSneak{player}).value();
        const auto result = functions.execute(cmd, source, h.queue);
        require(result && result->admissions == 1 && h.queue.size() == 2, "an unrelated pose does not block score reads");
        Host old(version, player_rules);
        const server::CommandSource previous{{}, old.bundle, {}, rules, *old.engine, 0, 1, false, level,
                                             &board, {true, "Alice"}};
        require(!functions.execute(cmd, previous, old.queue) && !old.queue.size(), "v14 remains closed");
    }
}
CIRCUIT_TEST("explicit score queries defer to publication without reserving a command or a replay key") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        const std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        require(board.create("S") && board.set({"Alice", "S"}, 3) && board.create("T") &&
                board.set({"Alice", "T"}, 1) && board.set({"Bob", "T"}, 0), "initial records");
        const auto original = board.image();
        server::CommandSource source{{}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice"}, true};
        CommandQueue none(0, UINT64_MAX);
        const auto check = [&](std::string_view line, std::int32_t value) {
            const auto result = functions.execute(line, source, none);
            require(result && result->reply == Reply::score_read && !result->last_read && !result->reads &&
                    !result->last_score && !result->admissions && result->query, line);
            const auto& query = *result->query;
            const auto view = server::score_query(board, query);
            require(view && view->result == value && server::score_query_result(board, query) == value, line);
        };
        constexpr auto get = "execute run scoreboard players get @s S";
        check(get, 3);
        check("execute run scoreboard objectives list", 2);
        check("execute run scoreboard players list", 2);
        check("execute run scoreboard players list @s", 2);
        check("execute run scoreboard players list absent", 0);
        require(!functions.execute("execute if score @s S matches 3 run scoreboard players get @s S", source, none),
                "a condition still cannot read across a pending mutation");
        source.score_reply_available = false;
        require(!functions.execute(get, source, none), "explicit replies need space");
        source.score_reply_available = true;
        source.sender.allowed = false;
        require(!functions.execute(get, source, none), "authorization required");
        source.sender.allowed = true;
        source.sender.player = {};
        require(!functions.execute(get, source, none), "self needs an actor");
        Host old(version, player_rules);
        const server::CommandSource legacy{{}, old.bundle, {}, rules, *old.engine, 0, 1, false, level,
                                           &board, {true, "Alice"}};
        require(!functions.execute(get, legacy, none) && !none.size() && none.next_admission() == UINT64_MAX &&
                board.image() == original, "earlier rules and persistent state remain unchanged");
    }
}

CIRCUIT_TEST("score actions validate syntax, authorization, reply space and counters before batch admission") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        const std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        require(board.create("S") && board.set({"Alice", "S"}, 3), "initial record");
        server::CommandSource source{{}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice"}};
        const auto reject = [&](std::string_view text, std::uint64_t id = 1, std::size_t capacity = 2) {
            CommandQueue queue(capacity, id);
            require(!functions.execute(text, source, queue) && queue.size() == 0 && queue.next_admission() == id, text);
        };
        constexpr auto cmd = "execute if score @s S matches 3 run scoreboard players add @s S 4";
        reject("execute run scoreboard players get @a S");
        reject("execute run scoreboard players get @s bad:name");
        reject("execute run scoreboard players list @s S");
        reject("execute if score @s S matches -1 run scoreboard players add @s S -1");
        reject("execute if score @s S matches -1 run scoreboard players set @s bad:name 0");
        reject(cmd, 0);
        reject(cmd, INT64_MAX);
        reject(cmd, 1, 0);
        source.score_reply_available = false;
        reject(cmd);
        source.score_reply_available = true;
        source.sender.allowed = false;
        reject("execute run scoreboard objectives remove S");
        source.sender.allowed = true;
        source.sender.player = {};
        reject("execute run scoreboard players add @s S 1");
        source.sender.player = "Alice";
        source.level = DimensionId::the_end;
        CommandQueue queue(1, INT64_MAX - 1);
        const auto result = functions.execute(cmd, source, queue);
        require(result && result->reply == Reply::score && result->last_score == INT64_MAX - 1 &&
                result->admissions == 1 && !result->writes, "last representable score command");
        const auto pending = queue.drain();
        require(pending.size() == 1 && pending.front().dimension == level &&
                std::get<ScoreMutation>(pending.front().body) == ScoreMutation{ScoreMutation::Add{{"Alice", "S"}, 4}} &&
                board.get({"Alice", "S"}) == 3, "global key, resolved name and no premature change");
        Host old(version, player_rules);
        const server::CommandSource legacy{{}, old.bundle, {}, rules, *old.engine, 0, 1, false, level,
                                           &board, {true, "Alice"}};
        require(!functions.execute("execute run scoreboard objectives remove S", legacy, old.queue) && !old.queue.size(),
                "new write syntax never opens on v14");
    }
}

CIRCUIT_TEST("score conditions require a single live operand and do not substitute stale player coordinates") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        const server::Functions functions;
        const std::map<std::string, std::int32_t> rules;
        server::Scoreboard board;
        require(board.create("S") && board.set({"Alice", "S"}, 3) && board.set({"Bob", "S"}, 8), "initial scores");
        const std::array players{server::CommandPlayer{player, "Alice", {}, 1},
                                 server::CommandPlayer{{2, 6}, "Bob", {1, 0, 0}, 1}};
        server::CommandSource source{{}, h.bundle, {}, rules, *h.engine, 0, 1, false, level,
                                     &board, {true, "Alice", players}};
        const auto ok = [&](auto command) {
            const auto result = functions.execute(command, source, h.queue);
            return result && result->reply == Reply::passed;
        };
        require(ok("execute if score @p[distance=1] S > @s S") &&
                ok("execute positioned 1 0 2 if score @a[name=Bob,limit=1] S matches 8") &&
                ok("execute positioned 1 0 2 if score @a[limit=1,sort=nearest] S matches 8"),
                "exact selector origins resolve after positioning");
        source.moving = true;
        for (auto text : {"execute if score @p[distance=1] S > @s S",
                          "execute unless score @a[name=gone,limit=1] S matches 1",
                          "execute positioned 1 ~ 2 if score @a[limit=1,sort=nearest] S matches 8",
                          "execute if score @a S matches 1", "execute if score @s S = @a S",
                          "execute run scoreboard players add @a[distance=0..1] S 1"})
            require(!functions.execute(text, source, h.queue) && !h.queue.size() &&
                    h.queue.next_admission() == 1, "no false hit, miss or admission on an unresolvable operand");
    }
}

} // namespace
} // namespace circuit::test::avatar
