// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"

namespace {
using namespace circuit;
using namespace circuit::test;
using avatar::Host;
using Frames = std::vector<protocol::Bytes>;

Frames packets(Host& host) {
    return host.selected({host.packet("set_objective"), host.packet("set_display_objective"),
                          host.packet("set_score"), host.packet("reset_score")});
}

CIRCUIT_TEST("live score commands publish the committed prefix to their requester and other viewers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host host(version, portal_rules, nullptr, 0, true);
        host.join();
        const auto other = host.network.connect(host.bundle.protocol);
        const auto bob = other->id();
        host.network.admit({other, {protocol::Uuid{1,6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        host.tick();
        const auto filter = std::vector{host.packet("set_objective"), host.packet("set_display_objective"),
                                        host.packet("set_score"), host.packet("reset_score")};
        std::size_t offset{};
        require(packets(host).empty() && host.selected(bob, offset, filter).empty(), "no empty board packets");
        host.command("scoreboard objectives add W dummy");
        host.command("scoreboard players set BOB W 5");
        host.command("scoreboard objectives setdisplay list W");
        host.command("scoreboard players set @s W 3");
        host.command("scoreboard players get @s W");
        host.command("scoreboard players add @s W 4");
        host.command("scoreboard players get @s W");
        host.sessions.process(host.network, host.out, *host.engine);
        host.out.flush();
        require(host.engine->score_snapshot().empty() && host.selected({host.packet("system_chat")}).empty() &&
                host.selected(bob, offset, filter).empty(), "neither a command nor a dependent query publishes at admission");
        host.tick();
        const server::ScoreWire scores(host.bundle.protocol);
        const auto board = Scoreboard::restore(host.engine->score_snapshot().image()).value();
        const Frames expected{scores.objective(board, "W"), scores.display(0, "W"), scores.score({"bob", "W"}, 5),
                              scores.score({"Alice", "W"}, 3), scores.score({"Alice", "W"}, 7)};
        require(host.selected(bob, offset, filter) == expected, "observer receives definitions and ordered values");
        auto with_chat = filter;
        with_chat.push_back(host.packet("system_chat"));
        const auto ordered = host.selected(with_chat);
        const auto three = host.wire.system_chat(protocol::nbt::text("Alice has 3 [W]"));
        const auto seven = host.wire.system_chat(protocol::nbt::text("Alice has 7 [W]"));
        const auto a = std::ranges::find(ordered, three);
        const auto b = std::ranges::find(ordered, expected.back());
        const auto c = std::ranges::find(ordered, seven);
        require(a < b && b < c && c != ordered.end(), "reads observe only preceding writes");
        require(board.get({"Alice", "W"}) == 7 && board.get({"bob", "W"}) == 5 && !board.get({"BOB", "W"}),
                "resolved holder case");
        auto saved = host.engine->dump();
        Host next(version, portal_rules, &saved, 0, false);
        next.join();
        next.tick();
        require(packets(next) == scores.snapshot(board), "rejoining non-operator receives the restored board");
        next.command("scoreboard players reset Alice");
        next.tick();
        require(next.engine->score_snapshot() == saved.scores && packets(next).empty(), "execution remains restricted");
    }
}

CIRCUIT_TEST("entity removals interleave with writes to old UUID holders in one HUD publication") {
    using M = ScoreMutation;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host host(version, portal_rules, nullptr, 0, true);
        host.join();
        host.tick();
        host.tick({SpawnItem{{3.5, 6., 3.5}, {}, {items::stone, 1}}, SpawnItem{{9.5, 6., 4.5}, {}, {items::coal, 1}},
                   M{M::Create{"S", ""}}, M{M::Display{1, "S"}}});
        const auto first = host.engine->appearance(avatar::level, {1})->uuid.text();
        const auto second = host.engine->appearance(avatar::level, {2})->uuid.text();
        packets(host);
        host.tick({M{M::Set{{first, "S"}, 3}}, RemoveEntity{{1}}, M{M::Add{{first, "S"}, 1}},
                   M{M::Set{{second, "S"}, 3}}, RemoveEntity{{2}}, M{M::Add{{second, "S"}, 7}}});
        const server::ScoreWire wire(host.bundle.protocol);
        const Frames expected{wire.score({first, "S"}, 3), wire.reset(first, {}), wire.score({first, "S"}, 1),
                              wire.score({second, "S"}, 3), wire.reset(second, {}), wire.score({second, "S"}, 7)};
        require(packets(host) == expected, "same UUID can acquire a new score after death");
        host.command("scoreboard players get " + first + " S");
        host.tick();
        require(host.selected({host.packet("system_chat")}) ==
                Frames{host.wire.system_chat(protocol::nbt::text(first + " has 1 [S]"))}, "the live HUD kept the later row");
    }
}

CIRCUIT_TEST("score responses belong to a connection generation while the mutation survives its departure") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host host(version, portal_rules, nullptr, 0, true);
        host.join();
        host.tick();
        const auto first = host.id;
        host.command("scoreboard objectives add A dummy");
        host.command("scoreboard players set @s A 9");
        host.command("scoreboard players get @s A");
        host.network.leave(first);
        host.join();
        require(first.slot == host.id.slot && first.generation != host.id.generation, "reuse the client slot");
        host.read = 0;
        host.tick();
        const auto replies = host.selected({host.packet("system_chat")});
        const auto value = host.wire.system_chat(protocol::nbt::text("Alice has 9 [A]"));
        require(std::ranges::find(replies, value) == replies.end(), "never deliver an old read to a new login");
        require(Scoreboard::restore(host.engine->score_snapshot().image())->get({"Alice", "A"}) == 9,
                "admitted value persisted");
        host.command("scoreboard players get @s A");
        host.tick();
        require(host.selected({host.packet("system_chat")}) == Frames{value}, "new login reads the value");
    }
}

CIRCUIT_TEST("score prefixes publish once during a freeze and reject foreign or inconsistent receipts") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host host(version, portal_rules, nullptr, 0, true);
        host.join();
        host.tick();
        host.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, host.out);
        const auto before = host.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(host.bundle, 7, {}, &before);
        const auto commit = [&](bool check) {
            host.sessions.process(host.network, host.out, *baseline);
            const auto commands = host.queue.drain();
            const auto receipt = host.engine->apply_command_prefix(commands);
            const auto reject = [&](auto damaged) {
                bool failed = false;
                try { host.sessions.commit_prefix(commands, damaged); }
                catch (const std::logic_error&) { failed = true; }
                require(failed, "invalid score outcome refused before publication");
            };
            if (check) {
                auto bad = receipt;
                bad.bossbars.push_back({commands.front().admission, {"demo:unused", BossMutation::Remove{}}, {}});
                reject(bad);
                bad = receipt;
                bad.scores.front().source = 0;
                reject(bad);
                bad = receipt;
                bad.scores.pop_back();
                reject(bad);
                bad = receipt;
                ++bad.scores.front().admission;
                reject(bad);
                bad = receipt;
                bad.scores.front().result = std::unexpected(ScoreError::invalid_name);
                reject(bad);
            }
            host.sessions.commit_prefix(commands, receipt);
            host.sessions.publish(*baseline, host.out);
            host.out.flush();
            require(host.engine->time() == before.time, "no world step");
        };
        host.command("scoreboard objectives add S dummy");
        host.command("scoreboard objectives setdisplay sidebar S");
        commit(true);
        require(packets(host).size() == 2, "once at first boundary");
        host.command("scoreboard players set @s S 5");
        commit(false);
        const server::ScoreWire wire(host.bundle.protocol);
        require(packets(host) == Frames{wire.score({"Alice", "S"}, 5)}, "second boundary only");
        host.sessions.publish(*baseline, host.out);
        host.out.flush();
        require(packets(host).empty(), "no repeat without advancing");
        host.engine->advance({});
        host.sessions.publish(*host.engine, host.out);
        host.out.flush();
        require(packets(host).empty() && host.engine->score_updates().size() == 3, "completed exactly once");
    }
}

CIRCUIT_TEST("rejected score arithmetic creates silent records visible to later reads and viewers") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host host(version, portal_rules, nullptr, 0, true);
        host.join();
        host.tick();
        host.command("scoreboard objectives add A dummy");
        host.command("scoreboard objectives setdisplay sidebar A");
        host.tick();
        require(packets(host).size() == 2, "objective shown before arithmetic");
        host.command("scoreboard players operation X A /= Y A");
        host.command("scoreboard players get X A");
        host.command("scoreboard players get Y A");
        host.tick();
        const auto replies = host.selected({host.packet("system_chat"), host.packet("set_score")});
        require(replies.size() == 3 &&
                replies[0] == host.wire.system_chat(protocol::nbt::colored_text("Cannot divide by zero", "red")) &&
                replies[1] == host.wire.system_chat(protocol::nbt::text("X has 0 [A]")) &&
                replies[2] == host.wire.system_chat(protocol::nbt::text("Y has 0 [A]")),
                "no live score packet, both new records readable");
        const auto state = host.engine->dump();
        auto board = Scoreboard::restore(state.scores.image()).value();
        require(board.size() == 2 && board.get({"X", "A"}) == 0 && board.get({"Y", "A"}) == 0, "both zeros persist");
        Host next(version, portal_rules, &state);
        next.join();
        next.tick();
        require(packets(next) == server::ScoreWire(next.bundle.protocol).snapshot(board),
                "an unauthorised viewer sees the snapshot after restore");
    }
}

CIRCUIT_TEST("earlier live rules and first-generation sessions retain their scoreboard boundary") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            Host host(version, rules, nullptr, 0, true, {}, false, 2, false, runtime::server_engine_factory(),
                      std::numeric_limits<std::size_t>::max(), rules == portal_rules ?
                      view::ChunkProjection::first_generation : view::ChunkProjection::current);
            host.join();
            host.tick();
            host.command("scoreboard objectives add x dummy");
            host.command("scoreboard objectives setdisplay list x");
            host.tick();
            require(host.engine->score_snapshot().empty() && packets(host).empty(), "no writes or display changes");
        }
    }
}


CIRCUIT_TEST("score-filtered commands reject stale groups and resume after score publication") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.command("scoreboard objectives add S dummy");
        h.command("scoreboard players set Alice S 1");
        h.tick();
        const auto next = h.queue.next_admission();
        h.command("scoreboard players add @s S 1");
        h.command("scoreboard players add @a[scores={S=1}] S 10");
        h.command("execute unless entity @a[scores={S=2}] run scoreboard players add @s S 100");
        h.tick();
        auto board = Scoreboard::restore(h.engine->score_snapshot().image()).value();
        require(board.get({"Alice", "S"}) == 2 && h.queue.next_admission() == next + 1,
                "pending writes do not leave a selectable old value");
        h.command("scoreboard players add @a[scores={S=2..}] S 4");
        h.tick();
        board = Scoreboard::restore(h.engine->score_snapshot().image()).value();
        require(board.get({"Alice", "S"}) == 6, "a fresh command reads the published value");
    }
}
} // namespace
