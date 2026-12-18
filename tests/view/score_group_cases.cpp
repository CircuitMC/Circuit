// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <circuit/contracts/replay.hpp>

namespace circuit::test::avatar {
namespace {
using Frames = std::vector<protocol::Bytes>;

net::ConnId second_player(Host& host) {
    host.join();
    const auto other = host.network.connect(host.bundle.protocol);
    host.network.admit({other, {protocol::Uuid{1, 6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
    host.tick();
    host.command("scoreboard objectives add S dummy");
    host.command("scoreboard objectives setdisplay list S");
    host.tick();
    host.selected({});
    return other->id();
}

CIRCUIT_TEST("grouped score commands publish roster order and one result before dependent reads") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        const auto bob = second_player(h);
        const auto filter = std::vector{h.packet("set_score"), h.packet("system_chat")};
        std::size_t cursor{};
        h.selected(bob, cursor, {});
        const server::ScoreWire wire(h.bundle.protocol);
        const auto reply = [&](auto line) { return h.wire.system_chat(protocol::nbt::text(line)); };
        h.command("scoreboard players set @a S 5");
        h.command("scoreboard players get @p[name=!Alice] S");
        h.command("scoreboard players operation @a S += @a[name=Alice,limit=1] S");
        h.command("scoreboard players get @a[name=bob,limit=1] S");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.selected(filter).empty() && h.queue.size() == 4, "no speculative reply or action for a read");
        const auto start = h.engine->dump();
        const TickInput input{h.engine->time() + 1, h.queue.drain()};
        const auto decoded = decode_tick_input(encode_tick_input(input)).value();
        require(decoded == input && decoded.commands.size() == 4, "replay contains resolved single writes");
        h.engine->advance(input.commands);
        Host replay(version, portal_rules, &start);
        replay.engine->advance(decoded.commands);
        require(replay.engine->dump() == h.engine->dump(), "same world without a live roster");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto a = wire.score({"Alice", "S"}, 5), b = wire.score({"bob", "S"}, 5);
        const auto c = wire.score({"Alice", "S"}, 10), d = wire.score({"bob", "S"}, 15);
        require(h.selected(filter) == Frames{a, b, reply("Scoreboard command result 10"), reply("bob has 5 [S]"),
                                            c, d, reply("Scoreboard command result 25"), reply("bob has 15 [S]")},
                "source also targeted, each operation uses the preceding value");
        require(h.selected(bob, cursor, filter) == Frames{a, b, c, d}, "only the sender sees feedback");
    }
}

CIRCUIT_TEST("frozen swaps retain every source outcome and do not repeat group feedback at tick close") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        second_player(h);
        h.command("scoreboard players set Alice S 2");
        h.command("scoreboard players set bob S 3");
        h.tick();
        h.selected({});
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto saved = h.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(h.bundle, 7, {}, &saved);
        h.command("scoreboard players operation @a S >< @a S");
        h.command("scoreboard players get Alice S");
        h.command("scoreboard players get bob S");
        h.sessions.process(h.network, h.out, *baseline);
        const auto requests = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(requests);
        require(receipt.scores.size() == 4 && receipt.scores[0].result == 2 && receipt.scores[1].result == 3 &&
                receipt.scores[2].result == 3 && receipt.scores[3].result == 3, "all intermediate results");
        auto damaged = receipt;
        damaged.scores.erase(damaged.scores.begin() + 1);
        bool rejected = false;
        try { h.sessions.commit_prefix(requests, damaged); }
        catch (const std::logic_error&) { rejected = true; }
        require(rejected, "a missing intermediate result is fatal even when the final values are unchanged");
        h.sessions.commit_prefix(requests, receipt);
        h.sessions.publish(*baseline, h.out);
        h.out.flush();
        const auto chat = h.packet("system_chat");
        const auto reply = [&](const char* text) { return h.wire.system_chat(protocol::nbt::text(text)); };
        require(h.engine->time() == saved.time && h.selected({chat}) == Frames{
                    reply("Scoreboard command result 6"), reply("Alice has 2 [S]"), reply("bob has 3 [S]")},
                "the final target values at each row boundary may differ from a fresh lookup");
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected({chat, h.packet("set_score")}).empty(), "the closing advance acknowledges no second group");
    }
}

CIRCUIT_TEST("overlapping score operations read earlier pairs and reply with the last result per target") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        const auto bob = second_player(h);
        h.command("scoreboard players set Alice S 2");
        h.command("scoreboard players set bob S 3");
        h.tick();
        h.selected({});
        std::size_t cursor{};
        h.selected(bob, cursor, {});
        const auto filter = std::vector{h.packet("set_score"), h.packet("system_chat")};
        const auto reply = [&](std::string_view text) { return h.wire.system_chat(protocol::nbt::text(std::string(text))); };
        const server::ScoreWire wire(h.bundle.protocol);
        const auto before = h.engine->dump();
        h.command("execute run scoreboard players operation @a S += @a S");
        h.command("execute run scoreboard players get bob S");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.queue.size() == 4 && h.selected(filter).empty(), "all four writes are still pending");
        const TickInput input{h.engine->time() + 1, h.queue.drain()};
        const auto replay = decode_tick_input(encode_tick_input(input)).value();
        h.engine->advance(input.commands);
        Host restored(version, portal_rules, &before);
        restored.engine->advance(replay.commands);
        require(replay == input && restored.engine->dump() == h.engine->dump(), "no live roster needed to replay");
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto a = wire.score({"Alice", "S"}, 4), b = wire.score({"Alice", "S"}, 7);
        const auto c = wire.score({"bob", "S"}, 10), d = wire.score({"bob", "S"}, 20);
        require(h.selected(filter) == Frames{a, b, c, d, reply("Scoreboard command result 27"), reply("bob has 20 [S]")} &&
                h.selected(bob, cursor, filter) == Frames{a, b, c, d}, "both update streams retain every arithmetic step");

        h.command("scoreboard players set @a S 2147483647");
        h.tick();
        h.selected({});
        h.command("scoreboard players operation @a S = @a S");
        h.command("scoreboard players operation Alice S += @a S");
        h.tick();
        require(h.selected({h.packet("system_chat")}) ==
                Frames{reply("Scoreboard command result -2"), reply("Scoreboard command result 2147483645")},
                "wrapped row totals and single-row last result");
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(3, first);
        h.command("scoreboard players operation @a S += @a S");
        h.sessions.process(h.network, h.out, *h.engine);
        require(!h.queue.size() && h.queue.next_admission() == first, "capacity checked for every operand");
    }
}

CIRCUIT_TEST("grouped scores refuse partial queue admissions and retain single-target arithmetic failures") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        second_player(h);
        const auto original = h.engine->score_snapshot();
        const auto first = h.queue.next_admission();
        h.queue = CommandQueue(2, first);
        h.command("scoreboard players add @s S 2");
        h.command("scoreboard players add @a S 1");
        h.command("scoreboard players get @a S");
        h.command("scoreboard players set @a[name=Absent] S 10");
        h.command("scoreboard players operation @a S %= #zero S");
        h.sessions.process(h.network, h.out, *h.engine);
        require(h.queue.size() == 1 && h.queue.next_admission() == first + 1 &&
                h.engine->score_snapshot() == original, "earlier queue intact without partial selection");

        h.command("scoreboard players operation @a[name=bob,limit=1] S /= #zero S");
        h.sessions.process(h.network, h.out, *h.engine);
        auto group = h.queue.drain();
        require(group.size() == 2, "the single-target operation fits");
        h.engine->advance(group);
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        const auto board = Scoreboard::restore(h.engine->score_snapshot().image()).value();
        require(board.get({"Alice", "S"}) == 2 && board.get({"bob", "S"}) == 0 && board.get({"#zero", "S"}) == 0,
                "only a committed divide fault materializes the zero pairs");
        h.queue = CommandQueue(32, INT64_MAX - 1);
        h.command("scoreboard players reset @a S");
        h.sessions.process(h.network, h.out, *h.engine);
        require(!h.queue.size() && h.queue.next_admission() == INT64_MAX - 1, "signed record ID space checked first");
    }
}

CIRCUIT_TEST("a frozen score batch publishes once and verifies every covered receipt") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        second_player(h);
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto saved = h.engine->dump();
        const auto baseline = runtime::strict_engine_factory()(h.bundle, 7, {}, &saved);
        h.command("scoreboard players set @a S 2147483647");
        h.command("scoreboard players get @p[name=bob] S");
        h.sessions.process(h.network, h.out, *baseline);
        const auto requests = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(requests);
        require(receipt.scores.size() == 2, "two frozen results");
        h.sessions.commit_prefix(requests, receipt);
        h.sessions.publish(*baseline, h.out);
        h.out.flush();
        const auto chats = std::vector{h.packet("system_chat")};
        require(h.selected(chats) == Frames{h.wire.system_chat(protocol::nbt::text("Scoreboard command result -2")),
                h.wire.system_chat(protocol::nbt::text("bob has 2147483647 [S]"))}, "wrapped sum then dependent read");
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected(chats).empty(), "completed prefix has no duplicate response");
    }
}
} // namespace
} // namespace circuit::test::avatar
