// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/command_target.hpp"
#include <algorithm>
#include <array>
#include <limits>

namespace {
using circuit::contracts::PlayerKey;
using circuit::server::CommandPlayer;
using circuit::server::select_command_player;
using circuit::test::require;

constexpr PlayerKey sender{4, 40}, near{3, 30}, far{1, 90}, equal{3, 20};
constexpr std::array roster{
    CommandPlayer{sender, "Alice", {0.5, 10.0, 0.5}, 0},
    CommandPlayer{near, "Alex", {-2.5, 14.0, 0.5}, 1},
    CommandPlayer{far, "Bob", {0.5, 10.0, -7.5}, 3},
    CommandPlayer{equal, "Carol", {0.5, 10.0, 5.5}, 0},
};

CIRCUIT_TEST("single player selectors filter before sorting and include both endpoints") {
    const auto choose = [](std::string_view token) { return select_command_player(token, sender, roster); };
    require(choose("@s") == sender && choose("@p") == sender && choose("Alex") == near && choose("alex") == near,
            "self, nearest and direct player names");
    require(choose("@p[gamemode=creative]") == near && choose("@p[gamemode=!survival]") == near,
            "positive and negative mode filters");
    require(choose("@s[distance=0,name=Alice]") == sender && !choose("@s[name=!Alice]") &&
            !choose("@s[name=Bob]"), "a filtered self cannot select another player");
    require(choose("@a[limit=1,distance=5..8,sort=furthest]") == far &&
            choose("@p[distance=..5,name=!Alice,sort=nearest]") == equal &&
            choose("@a[name=Alex,distance=5,limit=1]") == near, "closed 3D distances");
    require(choose("@a[limit=1,gamemode=spectator]") == far && choose("@p[distance=5.1..]") == far &&
            !choose("@p[distance=..4.9,name=!Alice]") && !choose("@p[name=Nobody]"), "zero and one match");
    const std::span<const CommandPlayer> single(roster.data(), 1);
    require(!select_command_player("@a", sender, single) && !select_command_player("@a[name=Alice]", sender, single) &&
            !select_command_player("@p", near, single), "a single connection cannot waive target constraints");
}

CIRCUIT_TEST("single player selector ties and arbitrary order are independent of connection order") {
    auto online = roster;
    const auto by_key = [](const auto& a, const auto& b) { return a.key < b.key; };
    std::ranges::sort(online, by_key);
    int count{};
    do {
        const auto choose = [&](std::string_view token) { return select_command_player(token, sender, online); };
        require(choose("@a[limit=1]") == far && choose("@a[limit=1,sort=arbitrary]") == far &&
                choose("@p[name=!Bob,sort=arbitrary]") == equal, "stable UUID order");
        require(choose("@p[name=!Alice]") == equal && choose("@a[distance=5,limit=1,sort=furthest]") == equal,
                "equal-distance UUID tie break");
        require(choose("@p") == sender && choose("Bob") == far, "connection order cannot hide a direct target");
        ++count;
    } while (std::ranges::next_permutation(online, by_key).found);
    require(count == 24, "every permutation");
}

CIRCUIT_TEST("direct player names follow admissions while selector names keep their original case") {
    auto lower = roster[1];
    lower.name = "bob";
    const auto mixed = roster[2];
    const auto check = [&](const auto& connected, PlayerKey first) {
        const auto select = [&](std::string_view name) { return select_command_player(name, sender, connected); };
        for (auto name : {"Bob", "bob", "BOB"}) {
            const auto* player = circuit::server::command_player_named(name, connected);
            require(player && player->key == first && select(name) == first, "first matching active admission");
        }
        require(select("@a[name=bob,limit=1]") == lower.key && select("@a[name=Bob,limit=1]") == mixed.key &&
                !select("@a[name=BOB,limit=1]"), "the filter treats each spelling separately");
    };
    check(std::array{roster[0], lower, mixed}, lower.key);
    const std::array after_leave{roster[0], mixed};
    require(select_command_player("bob", sender, after_leave) == mixed.key &&
            !select_command_player("@p[name=bob]", sender, after_leave), "departure removes the old spelling");
    check(std::array{roster[0], mixed, lower}, mixed.key);
    const std::array alone{roster[0]};
    require(!circuit::server::command_player_named("BoB", alone) && !select_command_player("bob", sender, alone),
            "no match after both departures");
}

CIRCUIT_TEST("single player selector errors cannot fall back to a sender or an arbitrary player") {
    for (auto token : {"", "@", "@e", "@r", "@n", "@a", "@p[]", "@a[]", "@a[sort=nearest]", "@a[limit=0]",
                       "@s[limit=1]", "@s[sort=nearest]", "@a[limit=2]", "@p[limit=2]", "@p[sort=random]",
                       "@p[name=]", "@p[name=!]", "@p[name=!!Bob]", "@p[name=Alice,name=Bob]", "@p[name=Bob,]",
                       "@p[,name=Bob]", "@p[name=Alice]x", "@p[name=Alice ]", "@p[name=Alice,type=minecraft:player]",
                       "@p[gamemode=invalid]", "@p[gamemode=0]", "@p[gamemode=survival,gamemode=survival]",
                       "@p[distance=..]", "@p[distance=-1]", "@p[distance=1e3]", "@p[distance=nan]",
                       "@p[distance=5..4]", "@p[distance=1...2]", "@p[distance=..1..2]", "@p[distance=1,distance=1]",
                       "@a[limit=1,limit=1]", "@a[limit=1,sort=nearest,sort=nearest]", "@a[limit=1,unknown=x]"})
        require(!select_command_player(token, sender, roster), token);
    auto bad = roster;
    bad[0].position.y = std::numeric_limits<double>::quiet_NaN();
    require(!select_command_player("@p", sender, bad), "invalid origin");
    require(!select_command_player("@p[name=bob]", sender, roster), "selector filters remain case-sensitive");
    require(!select_command_player(std::string(1025, 'x'), sender, roster), "bound the input");
}
CIRCUIT_TEST("execution targets distinguish missing players from a valid empty selector") {
    using circuit::server::execution_player;
    using circuit::server::valid_execution_target;
    const auto resolve = [](std::string_view token, bool any = false) {
        return execution_player(token, "Alice", roster, any, true, {});
    };
    require(resolve("boB").value() == &roster[2] && resolve("@s").value() == &roster[0], "resolved names");
    require(resolve("@a[name=nobody]", true).value() == nullptr && resolve("@s[name=alice]").value() == nullptr &&
            !resolve("nobody", true) && !resolve("@a") && !resolve("@a[name=Bob]"), "valid but empty or invalid");
    for (const auto bad : {"", "has space", "non-player", "@e", "@a[limit=0]", "abcdefghijklmnopq", "*"}) {
        require(!valid_execution_target(bad, true) && !resolve(bad, true), bad);
    }
    require(valid_execution_target("abcdefghijklmnop", true) && valid_execution_target("@a", true) &&
            !valid_execution_target("@a", false) && !execution_player("@a", "offline", roster, true, true, {}),
            "the caller must exist independently of the target");
    const auto origin = roster[2].position;
    require(execution_player("@p", "Alice", roster, false, true, origin).value() == &roster[2] &&
            execution_player("@s[distance=8]", "Alice", roster, false, true, origin).value() == &roster[0] &&
            !execution_player("@a[distance=1]", "Alice", roster, true, false, {}) &&
            execution_player("@a[gamemode=creative]", "Alice", roster, true, false, {}).value() == &roster[1],
            "spatial selectors use the execution position, not the actor");
    auto pending = roster;
    pending[2].positioned = false;
    require(!execution_player("@p[name=Bob]", "Alice", pending, false, true, {}) &&
            execution_player("@p[name=Alex]", "Alice", pending, false, true, {}).value() == &pending[1],
            "an uncertain candidate cannot look absent or outrank a known match");
}
} // namespace
