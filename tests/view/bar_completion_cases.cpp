// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include <array>

namespace circuit::test::avatar {
namespace {
void ask(Host& host, int transaction, std::string_view text) {
    host.input(host.play("command_suggestion").varint(transaction).string(text).take());
}

CIRCUIT_TEST("resource suggestions distinguish namespaces, segment starts, case and complete spellings") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        for (auto key : {"lane:clocks", "time", "clock_stamp", "day_time", "blue_lane:clock", "lane:clock",
                         "alternate:long_id", "day/time", "clock.stamp", "clock-stamp"})
            h.command("bossbar add " + std::string(key) + " \"Name\"");
        h.command("bossbar set lane:clock visible false");
        h.tick();
        require(h.engine->boss_snapshot().image().entries.size() == 10, "test bars created");
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{8, 9}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(peer->id(), offset, {});
        const auto next = h.queue.next_admission();
        const auto check = [&](int n, std::string_view input, int start, std::initializer_list<std::string_view> matches) {
            ask(h, n, input);
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const int count = start == 0 ? 0 : static_cast<int>(input.size()) - start;
            const auto expected = h.wire.suggestions(n, start, count, {matches.begin(), matches.size()});
            require(h.selected({h.packet("command_suggestions")}) == std::vector<Bytes>{expected}, input);
        };
        check(327, "/bossbar set ", 13, {"alternate:long_id", "blue_lane:clock", "lane:clock", "lane:clocks",
              "minecraft:clock-stamp", "minecraft:clock.stamp", "minecraft:clock_stamp",
              "minecraft:day/time", "minecraft:day_time", "minecraft:time"});
        check(328, "/bossbar remove time", 16, {"minecraft:day/time", "minecraft:day_time", "minecraft:time"});
        check(329, "bossbar set stamp", 12, {"minecraft:clock.stamp", "minecraft:clock_stamp"});
        check(330, "/bossbar set lane:clock", 13, {"blue_lane:clock", "lane:clocks"});
        check(331, "/bossbar set LANE:CLOCK", 13, {"blue_lane:clock", "lane:clock", "lane:clocks"});
        check(332, "/bossbar set id", 0, {});
        check(333, "/bossbar set :clock", 0, {});
        check(334, "/bossbar set minecraft:time", 0, {});
        check(335, "/bossbar set 🕓", 0, {});
        check(336, "/bossbar add ", 0, {});
        check(337, "/bossbar set " + std::string(257, 'a'), 0, {});
        require(h.queue.next_admission() == next &&
                h.selected(peer->id(), offset, {h.packet("command_suggestions")}).empty(), "private read only");
    }
}

CIRCUIT_TEST("frozen suggestions observe the preceding verdict and keep order with score reads across removal") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.selected({});
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto saved = h.engine->dump();
        auto closed = runtime::strict_engine_factory()(h.bundle, 7, {}, &saved);
        const std::vector filter{h.packet("system_chat"), h.packet("command_suggestions")};
        const auto publish = [&](const runtime::Engine& engine) {
            h.sessions.publish(engine, h.out);
            h.out.flush();
        };
        h.command("scoreboard objectives add Count dummy");
        h.command("scoreboard players set @s Count 1");
        ask(h, 1, "/bossbar set ");
        h.command(R"(bossbar add lane:clock "Start")");
        h.command("scoreboard players get @s Count");
        ask(h, 2, "/bossbar set ");
        h.command(R"(bossbar add lane:clock "Duplicate")");
        ask(h, 3, "/bossbar remove l");
        h.command("bossbar remove lane:clock");
        ask(h, 4, "/bossbar set ");
        h.sessions.process(h.network, h.out, *closed);
        h.out.flush();
        require(h.selected(filter).empty(), "no speculative matches");
        const auto commands = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(commands.size() == 5 && receipt.bossbars.size() == 3 && !receipt.bossbars[1].result,
                "only the writes were admitted");
        h.sessions.commit_prefix(commands, receipt);
        publish(*closed);
        const auto packets = h.selected(filter);
        constexpr std::array<std::string_view, 1> names{"lane:clock"};
        require(packets.size() == 10 && packets[2] == h.wire.suggestions(1, 0, 0, {}) &&
                packets[4] == h.wire.system_chat(protocol::nbt::text("Alice has 1 [Count]")) &&
                packets[5] == h.wire.suggestions(2, 13, 0, names) &&
                packets[7] == h.wire.suggestions(3, 16, 1, names) &&
                packets[9] == h.wire.suggestions(4, 0, 0, {}), "read each committed boundary, including rejection");
        publish(*closed);
        h.engine->advance({});
        publish(*h.engine);
        require(h.selected(filter).empty(), "neither a repeated publish nor tick close resends matches");
    }
}

CIRCUIT_TEST("command suggestions respect local authorization, historical rules and connection generations") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        const auto prior = h.id;
        h.command(R"(bossbar add lane:clock "Clock")");
        ask(h, 1, "/bossbar set ");
        h.network.leave(h.id);
        h.join();
        h.read = 0;
        h.tick();
        const std::vector filter{h.packet("command_suggestions")};
        require(prior.slot == h.id.slot && prior.generation != h.id.generation && h.selected(filter).empty(),
                "no stale transaction on the reused slot");
        ask(h, 2, "/bossbar set ");
        h.tick();
        constexpr std::array<std::string_view, 1> expected{"lane:clock"};
        require(h.selected(filter) == std::vector<Bytes>{h.wire.suggestions(2, 13, 0, expected)}, "fresh query");
        const auto saved = h.engine->dump();
        Host plain(id, portal_rules, &saved);
        plain.join();
        plain.tick();
        ask(plain, 3, "/bossbar set ");
        plain.tick();
        require(plain.selected(filter) == std::vector<Bytes>{plain.wire.suggestions(3, 0, 0, {})}, "no id exposure");
        Host old(id, player_rules, nullptr, 0, true);
        old.join();
        ask(old, 4, "/bossbar set ");
        old.tick();
        require(old.selected(filter).empty(), "no reply on the older protocol projection");
        Host recording(id, portal_rules, nullptr, 0, true, {}, false, 2, false, runtime::server_engine_factory(),
                       std::numeric_limits<std::size_t>::max(), view::ChunkProjection::first_generation);
        recording.join();
        ask(recording, 5, "/bossbar set ");
        recording.tick();
        require(recording.selected(filter).empty(), "first generation recording has no completion channel");
    }
}

CIRCUIT_TEST("queued suggestions share the existing HUD read limit and release every slot after publication") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.selected({});
        h.command(R"(bossbar add sample "Bar")");
        // A turn answers few suggestions. Reads of the scoreboard take the
        // other slots.
        constexpr int capacity = 4096, asked = 4;
        for (int n = 0; n < capacity - asked; ++n) h.command("scoreboard objectives list");
        for (int n = 0; n <= asked; ++n) ask(h, n, "/bossbar set ");
        h.command("scoreboard objectives list");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const std::vector filter{h.packet("command_suggestions"), h.packet("system_chat")};
        const auto overflow = h.selected(filter);
        const auto rejected = protocol::nbt::colored_text("Too many pending scoreboard requests", "red");
        require(overflow == std::vector<Bytes>{h.wire.suggestions(asked, 0, 0, {}), h.wire.system_chat(rejected)},
                "excess completions return an empty range, score reads keep their original rejection");
        h.tick();
        const auto packets = h.selected({h.packet("command_suggestions")});
        constexpr std::array<std::string_view, 1> expected{"minecraft:sample"};
        require(packets.size() == asked, "the existing limit is still usable");
        for (int n = 0; n < asked; ++n)
            require(packets[n] == h.wire.suggestions(n, 13, 0, expected), "retained transaction order");
        ask(h, 9999, "/bossbar set ");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.selected(filter) == std::vector<Bytes>{h.wire.suggestions(9999, 13, 0, expected)},
                "no write pending, answer immediately");
    }
}

CIRCUIT_TEST("boss player suggestions show translated selectors and the current roster only to authorized senders") {
    using protocol::nbt::Tag;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{8, 9}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        h.command(R"(bossbar add lane:clock "Meter")");
        h.tick();
        const std::vector channels{h.packet("command_suggestions")};
        std::size_t offset{};
        h.selected({});
        h.selected(peer->id(), offset, {});
        const auto next = h.queue.next_admission();
        const auto query = "/bossbar set lane:clock players ";
        ask(h, 761, query);
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        constexpr std::array<std::string_view, 8> matches{"@a", "@e", "@n", "@p", "@r", "@s", "Alice", "bob"};
        constexpr std::array keys{"allPlayers", "allEntities", "nearestEntity", "nearestPlayer", "randomPlayer", "self"};
        std::array<Tag, keys.size()> tags;
        std::array<const Tag*, matches.size()> pointers{};
        for (std::size_t i = 0; i < keys.size(); ++i) {
            tags[i] = Tag::compound();
            tags[i].set("translate", Tag::string(std::string("argument.entity.selector.") + keys[i]));
            pointers[i] = &tags[i];
        }
        require(h.selected(channels) == std::vector<Bytes>{h.wire.suggestions(761, 32, 0, matches, pointers)} &&
                h.selected(peer->id(), offset, channels).empty() && h.queue.next_admission() == next,
                "one private response with help only on the six selector heads");

        h.network.leave(peer->id());
        h.tick();
        h.selected({});
        ask(h, 762, query);
        h.tick();
        const auto expected = h.wire.suggestions(762, 32, 0, std::span{matches}.first(7), std::span{pointers}.first(7));
        require(h.selected(channels) == std::vector<Bytes>{expected}, "no disconnected player in the result");

        Host denied(version, portal_rules);
        denied.join();
        denied.tick();
        ask(denied, 763, query);
        denied.tick();
        require(denied.selected(channels) == std::vector<Bytes>{denied.wire.suggestions(763, 0, 0, {})},
                "no selector help or player name without authority");
    }
}

CIRCUIT_TEST("pending boss player suggestions share the reply boundary and only replace the unfinished field") {
    using protocol::nbt::Tag;
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.selected({});
        h.command(R"(bossbar add lane:clock "Time")");
        ask(h, 41, "/bossbar set lane:clock players ALICE");
        ask(h, 42, "bossbar set lane:clock players @a");
        ask(h, 43, "/bossbar set lane:clock players @a[n");
        ask(h, 44, "/bossbar set lane:clock players @a[name=b");
        ask(h, 45, "/bossbar set lane:clock players @a[name=Bob]");
        ask(h, 46, "/bossbar set lane:clock players Alice");
        ask(h, 47, "/bossbar set lane:clock players  ");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const std::vector channel{h.packet("command_suggestions")};
        require(h.selected(channel).empty(), "the pending write holds all seven reads");
        h.tick();

        constexpr std::array<std::string_view, 1> alice{"Alice"}, bracket{"["};
        constexpr std::array<std::string_view, 2> choices{"name=", "nbt="}, separators{",", "]"};
        auto name = Tag::compound(), nbt = Tag::compound();
        name.set("translate", Tag::string("argument.entity.options.name.description"));
        nbt.set("translate", Tag::string("argument.entity.options.nbt.description"));
        const std::array<const Tag*, 2> tips{&name, &nbt};
        const std::vector<Bytes> expected{
            h.wire.suggestions(41, 32, 5, alice), h.wire.suggestions(42, 33, 0, bracket),
            h.wire.suggestions(43, 35, 1, choices, tips), h.wire.suggestions(44, 41, 0, separators),
            h.wire.suggestions(45, 0, 0, {}), h.wire.suggestions(46, 0, 0, {}), h.wire.suggestions(47, 0, 0, {})};
        require(h.selected(channel) == expected, "private syntax, names, punctuation and empty ranges");
        h.tick();
        require(h.selected(channel).empty(), "no delayed or repeated completion");
    }
}

} // namespace
} // namespace circuit::test::avatar
