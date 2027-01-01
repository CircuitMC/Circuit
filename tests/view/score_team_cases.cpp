// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/team_command.hpp"
#include "../../src/server/score_wire.hpp"
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit;
using namespace circuit::server;
using test::require;

CIRCUIT_TEST("team-only boards retain one owner per member and selectors distinguish empty and inverted teams") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_replay(version, contracts::portal_rules);
        std::array online{CommandPlayer{{1, 2}, "alice", {1, 0, 0}, 1},
                          CommandPlayer{{3, 4}, "bob", {2, 0, 0}, 1}};
        Scoreboard board;
        const auto run = [&](std::string_view command, int expected) {
            const auto op = roster_team(command, bundle, online, online.front().key, &board);
            require(op.has_value(), "roster parse");
            if (const auto* q = std::get_if<ScoreQuery>(&*op)) {
                require(score_query_result(board, *q) == expected, "captured count");
                auto names = score_query(board, *q);
                require(names && names->result == expected, "console count");
                return;
            }
            int sum = 0;
            for (const auto& change : std::get<ScoreWrites>(*op).entries) {
                const auto result = board.apply(change);
                require(result.has_value(), "team mutation");
                sum += *result;
            }
            require(sum == expected, "command result");
        };
        run("team add amber", 1);
        run("team add cobalt \"Deep blue\"", 2);
        run("team join amber", 1);
        run("team join amber @a[team=]", 1);
        run("team join amber alice", 1);
        run("team list amber", 2);
        run("team modify amber friendlyFire false", 0);
        run("team modify amber deathMessageVisibility hideForOtherTeams", 0);
        require(!board.can_attack("alice", "bob") && board.can_attack("alice", "carol") &&
                board.death_visible("bob", "alice") && !board.death_visible("bob", "bob") &&
                !board.death_visible("bob", "carol"), "audiences use the victim team");
        auto snapshot = board.image();
        require(Scoreboard::restore(snapshot) == board && !board.holder_count(), "members are not scores");
        snapshot.teams.at("cobalt").members.insert("bob");
        require(!Scoreboard::restore(snapshot), "reject two owners");
        run("team join cobalt bob", 1);
        run("team leave @a[team=!amber,team=!]", 1);
        run("team list cobalt", 0);
        run("team list amber", 1);
        run("team leave nobody", 1);
        run("team empty amber", 1);
        run("team remove amber", 1);
        run("team list", 1);
        require(!roster_team("team join cobalt", bundle, online, {}, &board), "console has no implicit self");
        require(!roster_team("team join cobalt @a[team=cobalt,team=!amber]", bundle, online, {}, &board),
                "a positive team closes the filter");
    }
}

CIRCUIT_TEST("team joins reserve enough membership slots for the entire selector") {
    Scoreboard::Image image;
    auto& members = image.teams["red"].members;
    image.teams["blue"].display.text = "Blue";
    for (std::size_t i = 0; i < Scoreboard::max_scores - 2; ++i) members.emplace(std::to_string(i));
    auto board = Scoreboard::restore(image).value();
    const auto& bundle = **contracts::BundleRegistry::select_for_replay("java-1.21.8", contracts::portal_rules);
    const std::array online{CommandPlayer{{1, 1}, "alice", {}, 0}, CommandPlayer{{1, 2}, "bob", {}, 0}};
    const auto group = [&](std::string_view text) {
        return std::get<ScoreWrites>(roster_team(text, bundle, online, {}, &board).value());
    };
    const auto join = group("team join blue @a");
    require(fits_score_group(board, join, 0) && !fits_score_group(board, join, 1), "reserve pending writes");
    require(board.apply(group("team join red carol").entries.front()) && !fits_score_group(board, join, 0),
            "one free slot cannot admit two new members");
    require(board.apply(group("team join red alice").entries.front()) && !fits_score_group(board, join, 0),
            "one move and one new member still need one slot");
    require(board.apply(group("team leave carol").entries.front()) && fits_score_group(board, join, 0),
            "only the new member needs a slot");
    for (const auto& entry : join.entries) require(board.apply(entry).has_value(), "apply the entire join");
    require(fits_score_group(board, group("team join red @a"), 0) &&
            fits_score_group(board, group("team leave @a"), UINT64_MAX), "moves and leaves at capacity");
}

CIRCUIT_TEST("team packets use protocol-specific visibility, collision, reset color and membership modes") {
    for (const auto protocol : {769, 772}) {
        const ScoreWire wire(protocol);
        const auto hex = [](std::string_view digits) {
            circuit::protocol::Bytes result;
            constexpr std::string_view alphabet = "0123456789abcdef";
            for (std::size_t i = 0; i < digits.size(); i += 2)
                result.push_back(static_cast<std::byte>(16 * alphabet.find(digits[i]) + alphabet.find(digits[i + 1])));
            return result;
        };
        Scoreboard::Team team{};
        team.display.text = "amber";
        const bool modern = protocol == 772;
        require(wire.team("amber", team, false) == hex(modern ?
            "6605616d62657200080005616d6265720300001508000008000000" :
            "6705616d62657200080005616d6265720306616c7761797306616c776179731508000008000000"), "creation");
        require(wire.team("amber", team, true) == hex(modern ?
            "6605616d62657202080005616d62657203000015080000080000" :
            "6705616d62657202080005616d6265720306616c7761797306616c7761797315080000080000"), "settings");
        constexpr std::string_view players[]{"alice"};
        require(wire.members("amber", players, true) == hex(modern ?
            "6605616d626572030105616c696365" : "6705616d626572030105616c696365"), "join");
        require(wire.members("amber", players, false) == hex(modern ?
            "6605616d626572040105616c696365" : "6705616d626572040105616c696365"), "leave");
    }
}
} // namespace
