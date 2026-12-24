// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace circuit::test::avatar {
namespace {
constexpr PlayerKey second{8, 9};

auto connect_second(Host& h) {
    auto peer = h.network.connect(h.bundle.protocol);
    h.network.admit({peer, {protocol::Uuid{second.hi, second.lo}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
    h.tick();
    return peer;
}

CIRCUIT_TEST("experience resolves a complete audience then checks the point limit per player") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        h.join();
        auto peer = connect_second(h);
        const auto xp = h.packet("set_experience");
        std::size_t offset{};
        h.selected({});
        h.selected(peer->id(), offset, {});
        h.command("experience set @a 3 levels");
        h.tick();
        const std::vector<Bytes> both{h.wire.set_experience(0, 3, 0)};
        require(h.selected({xp}) == both && h.selected(peer->id(), offset, {xp}) == both,
                "both sessions receive exactly one experience packet");
        h.command("xp add BOB 27 levels");
        h.command("xp add @a[level=3] 1 levels");
        h.tick();
        require(h.engine->player(player)->xp_level == 3 && h.engine->player(second)->xp_level == 30,
                "an earlier queued change makes a level filter unavailable");
        h.selected({});
        h.selected(peer->id(), offset, {});
        h.command("xp set @a 50 points");
        h.tick();
        require(h.selected({xp}).empty() && h.selected(peer->id(), offset, {xp}) ==
                    std::vector<Bytes>{h.wire.set_experience(50.0f / 112, 30, 0)},
                "the higher-level player can receive 50 points while the lower one cannot");
        h.command("experience add @a[level=1..3] -1 levels");
        h.tick();
        require(h.engine->player(player)->xp_level == 2 && h.engine->player(second)->xp_level == 30,
                "later commands see current levels");
        h.command("gamemode creative @p[level=30]");
        h.tick();
        require(h.sessions.find(h.id)->profile.game_mode == 0 && h.sessions.find(peer->id())->profile.game_mode == 1,
                "single-target commands share level selection");
    }
}

CIRCUIT_TEST("level selectors combine with scores and reject a stale negative condition") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, portal_rules, nullptr, 0, true);
        h.join();
        auto peer = connect_second(h);
        h.command("scoreboard objectives add S dummy");
        h.command("scoreboard players set bob S 2");
        h.tick();
        h.command("xp add @a[scores={S=2},level=0] 5 levels");
        h.command("execute unless entity @a[level=5] run scoreboard players set Alice S 2");
        h.tick();
        require(h.engine->player(player)->xp_level == 0 && h.engine->player(second)->xp_level == 5,
                "both filters apply before any changes");
        h.command("xp add @a[level=0,scores={S=2}] 1 levels");
        h.tick();
        require(h.engine->player(player)->xp_level == 0 && h.engine->player(second)->xp_level == 5,
                "a pending level cannot be misread as a true unless");
        h.command("scoreboard players set @a[level=0] S 2");
        h.tick();
        h.command("xp add @a[level=0,scores={S=2}] 1 levels");
        h.tick();
        require(h.engine->player(player)->xp_level == 1 && h.engine->player(second)->xp_level == 5,
                "the published roster is available to scoreboard commands");
    }
}

CIRCUIT_TEST("experience selectors reject incomplete groups without consuming admissions") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        h.join();
        auto peer = connect_second(h);
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(1, first);
        for (auto command : {"xp set @a[level=-1] 1 levels", "xp add @a 2 bars", "xp set @a -1",
                             "xp add @a[level=1..] 2", "xp set @a 1 levels"})
            h.command(command);
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.next_admission() == first && h.queue.size() == 0, "invalid or oversized group is not split");
        h.command("xp add @a[limit=1] 2 levels");
        h.sessions.process(h.network, h.out, *h.engine);
        const auto commands = h.queue.drain();
        require(commands.size() == 1 && contracts::get<ChangeExperience>(commands.front().body).player == player,
                "the single remaining slot goes to the first connected player");
    }
}

CIRCUIT_TEST("multi-player experience requires local commands and the current player projection") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (int path : {0, 1, 2}) {
            Host h(game, path == 1 ? identity_rules : player_rules, nullptr, 1, path != 0, {}, false, 2, false,
                   runtime::server_engine_factory(), std::numeric_limits<std::size_t>::max(),
                   path == 2 ? view::ChunkProjection::first_generation : view::ChunkProjection::current);
            h.join();
            h.tick();
            const auto first = h.queue.next_admission();
            h.command("xp add @a 1 levels");
            h.command("experience add @s[level=0] 2 levels");
            h.sessions.process(h.network, h.out, *h.engine);
            require(h.queue.next_admission() == first, "disabled and historical paths reject selectors");
            h.command("xp add @s 1 levels");
            h.sessions.process(h.network, h.out, *h.engine);
            require(h.queue.next_admission() == first + (path != 0), "old self command keeps its permissions");
        }
    }
}
} // namespace
} // namespace circuit::test::avatar
