// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/command_target.hpp"
#include <array>
#include <limits>

namespace {
using namespace circuit;
using circuit::test::require;

CIRCUIT_TEST("a broadcast selector accepts filtered sets without relaxing one-player commands") {
    using Key = contracts::PlayerKey;
    using Keys = std::vector<Key>;
    constexpr Key alice{1, 7}, bob{1, 3}, cory{1, 4};
    std::array roster{
        server::CommandPlayer{alice, "alice", {0, 0, 0}, 1},
        server::CommandPlayer{bob, "bob", {3, 0, 4}, 0},
        server::CommandPlayer{cory, "Cory", {-3, 4, 0}, 0},
    };
    const auto targets = [&](std::string_view name) { return server::select_command_audience(name, alice, roster); };
    require(targets("@a") == Keys{alice, bob, cory} && targets("@a[name=!alice]") == Keys{bob, cory} &&
                targets("@a[name=bob]") == Keys{bob} && targets("@a[name=Bob]").empty(),
            "all players, exclusions and exact selector names");
    require(targets("@a[distance=5,gamemode=survival]") == Keys{bob, cory} &&
                targets("@a[limit=1,sort=nearest]") == Keys{alice} && targets("BOB") == Keys{bob},
            "a bounded selector retains the original single-player semantics");
    require(!server::select_command_player("@a", alice, roster) &&
                !server::select_command_player("@a[name=bob]", alice, roster) &&
                server::select_command_audience("@a", {9, 9}, roster).empty(),
            "no implicit targeting in other commands or from a missing source");
    for (auto invalid : {"@a[bad]", "@a[name=]", "@a[limit=0]", "@a[name=bob,name=Cory]", "@e", "@a[tag=bad]"})
        require(targets(invalid).empty(), invalid);
    roster.back().position.x = std::numeric_limits<double>::infinity();
    require(targets("@a").empty(), "an invalid later candidate invalidates the group");
}

CIRCUIT_TEST("explicit group limits and ordering do not turn a multi-target argument into a player") {
    using Key = contracts::PlayerKey;
    using Keys = std::vector<Key>;
    constexpr Key actor{1, 4}, first{1, 2}, second{1, 3};
    std::array players{
        server::CommandPlayer{actor, "Alice", {0.5, 10, 0.5}, 1},
        server::CommandPlayer{first, "bob", {1.5, 10, 0.5}, 0},
        server::CommandPlayer{second, "Bob", {3.5, 10, 0.5}, 0},
    };
    const auto targets = [&](auto token) { return server::select_command_audience(token, actor, players); };
    require(targets("@a") == Keys{actor, first, second} && targets("@e[type=player,limit=2]") == Keys{first, second} &&
            targets("@p[x=4,limit=2]") == Keys{second, first} && targets("@n[type=player]") == Keys{actor} &&
            targets("@a[sort=furthest]") == Keys{second, first, actor}, "shared recipient ranking");
    players[1].yaw = 90;
    require(server::select_command_player("@n[type=player,x=1.5,distance=0]", actor, players) == first &&
            server::select_command_player("@e[type=player,y_rotation=90,limit=1]", actor, players) == first &&
            !server::select_command_player("@p[limit=2,name=bob]", actor, players), "singular command guard");
    require(targets("@e[type=player,name=Bob]") == Keys{second} && targets("@e[tag=test]").empty() &&
            targets("@p[limit=bad]").empty(), "selector names and invalid syntax have no fallback");
}
} // namespace
