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

CIRCUIT_TEST("adventure selectors are enabled by the actor's rules, never by a candidate") {
    using circuit::server::match_player_selector;
    using circuit::server::select_command_audience;
    auto online = roster;
    online[1].game_mode = 2;
    online[1].adventure = true;
    const auto positive = "@a[gamemode=adventure]";
    const auto negative = "@a[gamemode=!adventure]";
    require(!match_player_selector(positive, sender, online, true) &&
            !match_player_selector(negative, sender, online, true) &&
            !match_player_selector(negative, {}, online, true) &&
            !match_player_selector(negative, {}, {}, true), "no mode filter without an eligible source");
    online[0].adventure = true;
    require(select_command_audience(positive, sender, online) == std::vector{near} &&
            select_command_audience(negative, sender, online) == std::vector{sender, far, equal} &&
            select_command_player("@p[gamemode=adventure]", sender, online) == near &&
            select_command_audience("@a[gamemode=!adventure,gamemode=!survival]", sender, online) == std::vector{far},
            "positive, negative and repeated exclusions");
    require(!match_player_selector("@a[gamemode=adventure,gamemode=survival]", sender, online, true) &&
            !match_player_selector("@a[gamemode=!creative,gamemode=adventure]", sender, online, true) &&
            !match_player_selector("@a[gamemode=2]", sender, online, true), "mode syntax stays strict");
}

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

CIRCUIT_TEST("player selection allows bounded ordered groups only in a multi-target argument") {
    using Matches = std::vector<const CommandPlayer*>;
    const auto resolve = [](std::string_view token, bool multi = true) {
        return circuit::server::match_player_selector(token, sender, roster, multi);
    };
    require(resolve("@a[limit=2]").value() == Matches{&roster[2], &roster[3]} &&
            resolve("@a[limit=1]").value() == Matches{&roster[2]} &&
            resolve("@p[limit=3]").value() == Matches{&roster[0], &roster[3], &roster[1]} &&
            resolve("@a[sort=furthest]").value() == Matches{&roster[2], &roster[3], &roster[1], &roster[0]} &&
            resolve("@a[limit=2147483647]").value().size() == roster.size(),
            "filter before limit, break distance ties by key and cap allocation by roster size");
    require(resolve("@e[type=player,distance=5,sort=nearest,limit=2]").value() == Matches{&roster[3], &roster[1]} &&
            resolve("@n[name=!Alice,type=minecraft:player]", false).value() == Matches{&roster[3]} &&
            resolve("@e[type=player,name=absent]").value().empty(), "player-only entity selectors");
    require(resolve("@a[name=!Alice,name=!Alex]").value() == Matches{&roster[2], &roster[3]} &&
            resolve("@a[gamemode=!creative,gamemode=!spectator]").value() == Matches{&roster[0], &roster[3]},
            "repeated exclusions narrow the same player group");
    for (auto token : {"@e[type=player]", "@e[type=player,name=Bob]", "@p[limit=2,name=Bob]", "@n[type=player,limit=2]"})
        require(!resolve(token, false), token);
    for (auto token : {"@e", "@n", "@n[limit=1]", "@e[type=player,type=player]", "@e[type=minecraft:item]",
                       "@e[type=!player]", "@e[type=other:player]", "@p[type=player]", "@a[sort=random]",
                       "@a[name=!Bob,name=Alex]", "@a[name=Bob,name=!Alex]", "@p[gamemode=survival,gamemode=!spectator]",
                       "@a[gamemode=!creative,gamemode=survival]",
                       "@s[limit=2]", "@p[limit=-1]", "@a[limit=+2]", "@a[limit=2,limit=2]", "@a[limit=2147483648]",
                       "@e[type=player,limit=0]", "@a[limit=1.5]", "@a[limit=1x]", "@a[limit=3,sort=bad]"})
        require(!resolve(token), token);
}

CIRCUIT_TEST("selector origins are exact decimal axes independent of actor and inherited coordinates") {
    using Matches = std::vector<const CommandPlayer*>;
    using circuit::server::match_player_selector;
    const auto resolve = [](std::string_view token) {
        return match_player_selector(token, sender, roster, true);
    };
    require(resolve("@s[x=-2.5,y=14,distance=5]").value() == Matches{&roster[0]} &&
            resolve("@n[z=-7.5,type=player,distance=0]").value() == Matches{&roster[2]} &&
            resolve("@p[y=14,x=-2.5,limit=2]").value() == Matches{&roster[1], &roster[0]} &&
            match_player_selector("@a[y=10,distance=0]", sender, roster, true, true,
                                  roster[2].position).value() == Matches{&roster[2]}, "axis overrides and exact coordinates");
    require(!match_player_selector("@a[x=1]", {}, roster, true) &&
            !match_player_selector("@a[x=1,y=1,z=1,distance=1]", sender, roster, true, false) &&
            !match_player_selector("@a", PlayerKey{9, 9}, roster, true), "no invented position or ambiguous actor");
    for (auto token : {"@s[x=]", "@p[x=~]", "@a[z=1x]", "@p[y=1,y=2]", "@a[x=1,x=1]", "@e[type=player,z=nan]",
                       "@a[x=1e3]", "@a[x=-+1]", "@a[y=inf]", "@a[z=--1]", "@s[dx=~1]"})
        require(!resolve(token), token);
    auto invalid = roster;
    invalid.back().positioned = false;
    require(!match_player_selector("@p[x=0.5,limit=1]", sender, invalid, true) &&
            match_player_selector("@p[name=Alice,z=0]", sender, invalid, true).value().size() == 1,
            "a pending contender invalidates the result, a filtered player does not");
}

CIRCUIT_TEST("selector rotation wraps both endpoints and checks the requested axis on every candidate") {
    using Matches = std::vector<const CommandPlayer*>;
    auto players = roster;
    players[0].yaw = 180;
    players[1].yaw = -170;
    players[2].yaw = 530;
    players[2].pitch = -22.5f;
    const auto resolve = [&](std::string_view token) {
        return circuit::server::match_player_selector(token, sender, players, true);
    };
    require(resolve("@a[y_rotation=170..-170]").value() == Matches{&players[0], &players[1], &players[2]} &&
            resolve("@p[y_rotation=-180]").value() == Matches{&players[0]} &&
            resolve("@a[x_rotation=-22.5..-10,y_rotation=170]").value() == Matches{&players[2]} &&
            resolve("@a[y_rotation=-90..0]").value() == Matches{&players[3]}, "wrapped and inclusive ranges");
    for (auto token : {"@s[y_rotation=inf]", "@p[x_rotation=1e1]", "@a[y_rotation=0...1]", "@a[y_rotation=..]",
                       "@s[y_rotation=0,y_rotation=1]", "@s[x_rotation=0,x_rotation=1]", "@p[x_rotation=0..1..2]"})
        require(!resolve(token), token);
    players.back().yaw = std::numeric_limits<float>::quiet_NaN();
    require(!resolve("@a[limit=1,y_rotation=-180]") &&
            resolve("@a[x_rotation=0]").value().size() == 3, "invalid requested axes cannot publish a partial group");
    players.back().positioned = false;
    require(!resolve("@a[x_rotation=0]"), "an unconfirmed pose is not a non-match");
}

CIRCUIT_TEST("selector volumes use signed block extents and intersect the standing body before sorting") {
    using circuit::server::match_player_selector;
    using Matches = std::vector<const CommandPlayer*>;
    const std::array players{
        CommandPlayer{sender, "alice", {8.5, -60, 6.5}, 1},
        CommandPlayer{near, "bob", {9.5, -60, 6.5}, 0},
        CommandPlayer{far, "carol", {5.5, -60, 6.5}, 0},
    };
    const auto pick = [&](std::string_view token) { return match_player_selector(token, sender, players, true).value(); };
    const Matches all{&players[0], &players[1], &players[2]}, pair{&players[0], &players[1]};
    require(pick("@a[dx=0]") == pair && pick("@a[dx=-3]") == all && pick("@a[dx=-2]") == pair &&
            pick("@a[dx=-2.7]") == all && pick("@a[dy=-1]") == pair && pick("@a[z=7,dz=-1]") == pair &&
            pick("@a[z=7,dz=0]").empty(), "unspecified axes span a block, independent of delta sign");
    require(pick("@a[x=8.8,dx=0]") == pair && pick("@a[x=8.800000011920929,dx=0]") == Matches{&players[1]} &&
            pick("@a[x=7.2,dx=0]") == Matches{&players[0]} && pick("@a[x=7.19,dx=0]").empty() &&
            pick("@a[y=-61,dy=0]").empty() && pick("@a[y=-58.2,dy=0]").empty() && pick("@a[y=-58.21,dy=0]") == pair,
            "strict face contact at the measured single-precision player dimensions");
    require(pick("@e[type=player,x=10,y=-61,z=7,dx=-5,dy=1,dz=-1,sort=furthest,limit=2]") ==
                Matches{&players[2], &players[0]} && pick("@a[dx=-3,distance=1..2]") == Matches{&players[1]},
            "distance checks and ordering use the origin, not the nearest box surface");
    require(!match_player_selector("@a[dy=0]", {}, players, true) &&
            !match_player_selector("@e[type=player,dx=1]", sender, players, false) &&
            !match_player_selector("@a[dx=1]", sender, players, true, false), "no implicit origin or cardinality waiver");
}

CIRCUIT_TEST("selector volumes distinguish known player poses from unavailable or unfinished updates") {
    using circuit::server::match_player_selector;
    auto players = roster;
    players[0].pose = 5;
    const auto resolve = [&](std::string_view token) { return match_player_selector(token, sender, players, true); };
    require(resolve("@s[y=11.5,dy=0]").value().empty() && resolve("@s[y=11.49,dy=0]").value().size() == 1,
            "crouching height");
    players[0].pose = 3;
    require(resolve("@s[y=10.61,dy=0]").value().empty() && resolve("@s[y=10.59,dy=0]").value().size() == 1,
            "crawling height");
    players.back().pose.reset();
    require(!resolve("@p[dx=2]") && resolve("@p[dx=2,name=Alice]").value().size() == 1 &&
            resolve("@a").value().size() == roster.size(), "only volume selectors require a known body");
    players.back().pose = 0;
    players.back().positioned = false;
    require(!resolve("@e[type=player,dy=0]"), "uncertain collision is not an empty region");
    for (auto bad : {"@a[dx=1,dx=1]", "@p[dy=~1]", "@a[dz=nan]", "@p[dy=]", "@a[dz=1e9]",
                     "@a[x=999999999999999999,dx=0]", "@p[dx=+1]", "@p[dz=-1..2]"})
        require(!resolve(bad), bad);
}

CIRCUIT_TEST("open selector rotations keep both inclusive circular endpoints at fractional angles") {
    using Matches = std::vector<const CommandPlayer*>;
    auto players = roster;
    players[0].yaw = players[0].pitch = -1.125f;
    players[1].yaw = players[1].pitch = -1;
    players[2].yaw = players[2].pitch = -0.875f;
    players[3].yaw = players[3].pitch = 0;
    const auto pick = [&](std::string_view token) {
        return circuit::server::match_player_selector(token, sender, players, true).value();
    };
    const Matches span{&players[0], &players[1], &players[3]};
    require(pick("@a[y_rotation=0..]") == span && pick("@a[x_rotation=0..]") == span &&
            pick("@a[y_rotation=..-1]") == span && pick("@a[x_rotation=..-1]") == span,
            "the upper endpoint includes minus one but excludes the last fraction of a degree");
    require(pick("@a[x_rotation=..0]") == Matches{&players[3]} &&
            pick("@a[y_rotation=-1..]") == Matches{&players[1]} &&
            pick("@a[y_rotation=..-0.5]").size() == players.size(),
            "half-open input can resolve to a single point or a wrapped interval");
    for (auto token : {"@s[x_rotation=..-]", "@a[y_rotation=..+1]", "@p[x_rotation=..1..]", "@a[y_rotation=...5]"})
        require(!circuit::server::match_player_selector(token, sender, players, true), token);
}

CIRCUIT_TEST("command integer ranges parse both inclusive endpoints with no coercion or overflow") {
    using circuit::server::IntegerRange;
    const auto above = IntegerRange::parse("-1..");
    const auto below = IntegerRange::parse("..-1");
    require(above && above->contains(INT32_MAX) && above->contains(-1) && !above->contains(-2) &&
            below && below->contains(INT32_MIN) && below->contains(-1) && !below->contains(0), "open bounds");
    require(IntegerRange::parse("0")->contains(0) && !IntegerRange::parse("0")->contains(1) &&
            IntegerRange::parse("-2147483648..2147483647")->contains(0), "closed bounds and exact zero");
    for (auto bad : {"", "..", "1..-1", "1..2..3", "+1", "1e9", " 1", "1 ", "-", "1..1.5", "1...2",
                     "2147483648", "-2147483649..", "..2147483648", "1..+2"})
        require(!IntegerRange::parse(bad), bad);
}

CIRCUIT_TEST("level filters use confirmed experience and inclusive nonnegative bounds") {
    auto players = roster;
    players[0].xp_level = 0;
    players[1].xp_level = 1;
    players[2].xp_level = 4;
    players[3].xp_level = INT32_MAX;
    const auto choose = [&](std::string_view token) {
        return circuit::server::select_command_audience(token, sender, players);
    };
    using Keys = std::vector<PlayerKey>;
    require(choose("@a[level=..0]") == Keys{sender} && choose("@a[level=1..4]") == Keys{near, far} &&
            choose("@a[level=4..]") == Keys{far, equal} && choose("@a[level=2147483647]") == Keys{equal},
            "inclusive open and closed ranges");
    require(choose("@p[level=1..,name=!Alex]") == Keys{equal} &&
            choose("@e[type=player,level=0,gamemode=survival]") == Keys{sender},
            "filter first and rank afterwards");
    for (auto bad : {"@a[level=-1]", "@a[level=-1..]", "@s[level=..-1]", "@p[level=1..0]",
                     "@a[level=1,level=1]", "@a[level=1.0]", "@a[level=..]", "@a[level=2147483648]"})
        require(!circuit::server::valid_player_selector(bad, true), "invalid level syntax");
    players.back().xp_level.reset();
    require(!circuit::server::execution_player("@a[level=0]", "Alice", players, true, true, {}),
            "unknown level invalidates the entire selector, even under unless");
    require(choose("@a[name=!Carol,level=0]") == Keys{sender} && choose("@s[level=0]") == Keys{sender},
            "a player outside the candidate set does not block selection");
    require(choose("@a") == Keys{sender, near, far, equal}, "selectors that do not read levels stay available");
}

CIRCUIT_TEST("player target hints keep insertion ranges distinct from selector execution") {
    using circuit::server::player_target_hints;
    using circuit::server::player_selector_error;
    using Words = std::vector<std::string_view>;
    const Words heads{"@a", "@e", "@n", "@p", "@r", "@s"};
    const auto all = player_target_hints("");
    require(all.names && all.options == heads && all.start == 0, "both names and syntax");
    for (auto token : {"@", "@A", "@b"}) {
        const auto options = player_target_hints(token);
        require(!options.names && options.options == heads && options.start == 0, token);
    }
    for (auto token : heads) {
        const auto open = player_target_hints(token);
        require(open.start == 2 && open.options == Words{"["}, "append a bracket");
    }
    const auto options = player_target_hints("@a[");
    require(options.start == 3 && options.options.size() == 20 && std::ranges::is_sorted(options.options) &&
            std::ranges::find(options.options, "type=") == options.options.end(), "player arguments");
    const auto partial = player_target_hints("@a[n");
    require(partial.start == 3 && partial.options == Words{"name=", "nbt="}, "replace an unfinished option");
    for (auto token : {"@a[name=", "@a[name=!", "@a[name=b"}) {
        const auto tail = player_target_hints(token);
        require(tail.start == std::string_view(token).size() && tail.options == Words{",", "]"}, token);
    }
    const auto more = player_target_hints("@a[limit=2,");
    require(more.start == 11 && more.options.size() == 19 &&
            std::ranges::find(more.options, "limit=") == more.options.end(), "no second limit");
    const auto map = player_target_hints("@a[scores={one=1,two=2},n");
    require(map.start == 24 && map.options == partial.options, "a score map is one field");
    require(player_target_hints("Bob").names && !player_target_hints("Bad Name").names &&
            player_target_hints("@a[name=a]").options.empty() &&
            player_target_hints(std::string(1025, 'x')).options.empty(), "bounded token");
    constexpr std::string_view invalid = "@a[name=Alice,limit=-2]";
    const auto why = player_selector_error(invalid);
    require(why && why->offset == invalid.find('-') && why->reason == "argument.entity.options.limit.toosmall" &&
            !player_selector_error("@a[limit=2]") && !player_selector_error("@a[name=limit=0]") &&
            !player_selector_error("@a[bad=1,limit=0]"), "cursor after a validated prefix only");
    require(!circuit::server::valid_player_selector("@r", true) &&
            !circuit::server::valid_player_selector("@a[advancements={example:root={a=true,b=2}}]", true) &&
            !circuit::server::valid_player_selector("@a[advancements={},advancements={}]", true),
            "unknown roots and malformed advancement filters are rejected");
    require(circuit::server::valid_player_selector("@a[advancements={}]", true) &&
            circuit::server::valid_player_selector("@a[advancements={story/root=true,x:y={one=false,two=true}},limit=4]", true),
            "an advancement map with nested criterion groups occupies one selector option");
}

CIRCUIT_TEST("a persistent audience distinguishes an empty score or location result from an unresolved one") {
    using circuit::server::match_player_selector;
    using circuit::server::SelectorReadiness;
    auto players = roster;
    const auto settle = [&](std::string_view token) {
        return match_player_selector(token, sender, players, true, true, {}, nullptr, SelectorReadiness::settled);
    };
    require(settle("@a[distance=100..]").value().empty() && settle("@a[name=nobody]").value().empty(),
            "stable, valid empty groups");
    require(!settle("@a[scores={Count=1}]"), "scores unavailable");
    players.back().positioned = false;
    require(!settle("@a[sort=nearest]") && !settle("@a[sort=furthest,limit=1]") &&
            !settle("@a[distance=100..]"), "a pending peer cannot be dropped from a ranked or spatial group");
    require(settle("@a[name=Bob,distance=..10]").value().size() == 1 && settle("@a").value().size() == roster.size(),
            "unrelated movement does not block a known audience");
    require(match_player_selector("@a[distance=100..]", sender, players, true).value().empty(),
            "existing commands retain the current-position policy");
    players[0].positioned = false;
    require(!settle("@a[name=Bob,distance=..10]") && settle("@a[name=Bob]").value().size() == 1,
            "a relative distance needs a ready source even when it is not itself in the audience");
}


CIRCUIT_TEST("a command target ends after its option list and loses only optional spaces") {
    using circuit::server::compact_player_target;
    using circuit::server::player_target_size;
    const auto rest = [](std::string_view text) { return text.substr(player_target_size(text)); };
    require(rest("Bob hi") == " hi" && rest("@a hi") == " hi" && rest("@a") == "" && rest("") == "", "plain targets");
    require(rest("@a[name=Bob, limit = 1] hi") == " hi", "spaces between options");
    require(rest("@a[scores={a=1.., b=2}, name=\"x ] y\"] [hi]") == " [hi]", "nested lists and quoted brackets");
    require(rest("@a[name='a\\'] b'] c") == " c", "escaped quote");
    for (auto open : {"@a[", "@a[name=Bob hi", "@a[scores={a=1] hi", "@a[name=\"Bob] hi"})
        require(player_target_size(open) == std::string_view::npos, "unterminated list");
    require(compact_player_target("@a[ name = Bob , scores = { a = 1.. } ]") == "@a[name=Bob,scores={a=1..}]", "option spaces");
    require(compact_player_target("@a[name=\"x , y\"]") == "@a[name=\"x , y\"]", "quoted spaces stay");
    require(compact_player_target("@a[name=x y]") == "@a[name=x y]", "a split word stays invalid");
}
} // namespace
