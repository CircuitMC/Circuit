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
} // namespace
