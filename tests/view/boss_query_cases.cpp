// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/bossbar.hpp"
#include "../../src/view/command_help.hpp"
#include <algorithm>
#include <array>
#include <span>

namespace circuit::test::avatar {
namespace {
using Field = view::BossRead::Field;
using Frames = std::vector<Bytes>;

protocol::nbt::Tag feedback(const Bytes& frame) {
    auto packet = protocol::open_packet(frame).value();
    auto tag = protocol::nbt::read_network(packet.fields).value();
    require(!packet.fields.boolean().value() && !packet.fields.remaining(), "feedback is a complete chat component");
    return tag;
}

void complete(Host& host, int number, std::string_view text) {
    host.input(host.play("command_suggestion").varint(number).string(text).take());
}

CIRCUIT_TEST("boss value queries reach other operators once even when waiting for a write") {
    // Both echo recordings share the value reply and keep the list private.
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto menu = view::operator_menu(bundle, 2, true, true, {.operations = true});
        Host h(version, portal_rules, nullptr, 0, true, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, menu.help);
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{1, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        std::size_t offset{};
        const std::vector chat{h.packet("system_chat")};
        h.selected({});
        h.selected(bob, offset, {});
        h.command(R"(bossbar add meter "Meter")");
        h.command("bossbar set meter value 5");
        const auto read = [&] {
            h.command("bossbar get meter value");
            h.command("bossbar list");
            h.tick();
            return h.selected(bob, offset, chat);
        };
        const auto queued = read();
        const auto direct = read();
        require(queued.size() == 3 && direct.size() == 1 && queued.back() == direct.front(),
                "create, set and value, then only the immediate value");
        const auto line = feedback(queued.back());
        const auto& answer = line.find("with")->items().at(1);
        require(line.find("translate")->text() == "chat.type.admin" &&
                answer.find("translate")->text() == "commands.bossbar.get.value" &&
                answer.find("with")->items().at(1).find("")->integer() == 5, "the committed value");
        h.command("gamerule sendCommandFeedback false");
        h.tick();
        h.selected({});
        h.selected(bob, offset, {});
        h.command("bossbar set meter value 6");
        require(read().empty() && h.selected(chat).empty(), "deferred successes respect disabled feedback");
    }
}

CIRCUIT_TEST("boss reads follow each score and bar receipt without waiting for thaw or consuming admissions") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.selected({});
        h.sessions.ticking({20, true, 0}, view::Sessions::TickNotice::none, h.out);
        const auto before = h.engine->dump();
        auto closed = runtime::strict_engine_factory()(h.bundle, 7, {}, &before);
        const auto channels = std::vector{h.packet("system_chat"), h.packet("command_suggestions"), h.packet("boss_event")};
        h.command("scoreboard objectives add Count dummy");
        h.command("scoreboard players set @s Count 1");
        h.command("bossbar list");
        h.command(R"(bossbar add circuit:c1 "First")");
        h.command("bossbar get circuit:c1 max");
        h.command("bossbar set circuit:c1 value 234");
        h.command("bossbar get circuit:c1 value");
        h.command(R"(bossbar add circuit:c1 "Other")");
        h.command("scoreboard players get @s Count");
        h.command(R"(bossbar add circuit:ao "Second")");
        h.command("bossbar list");
        complete(h, 27, "/bossbar get cir");
        h.command("bossbar set circuit:c1 visible false");
        h.command("bossbar get circuit:c1 visible");
        h.command("bossbar remove circuit:c1");
        h.command("bossbar get circuit:c1 max");
        complete(h, 28, "bossbar get circuit:");
        h.sessions.process(h.network, h.out, *closed);
        h.out.flush();
        require(h.selected(channels).empty(), "no replies before the command prefix");
        const auto commands = h.queue.drain();
        const auto receipt = h.engine->apply_command_prefix(commands);
        require(commands.size() == 8 && receipt.scores.size() == 2 && receipt.bossbars.size() == 6 &&
                receipt.bossbars[2].result == std::unexpected(BossError::duplicate), "only mutations were admitted");
        h.sessions.commit_prefix(commands, receipt);
        h.sessions.publish(*closed, h.out);
        h.out.flush();
        const auto got = h.selected(channels);
        require(got.size() == 17, "exactly one reply per command");
        const auto modern = h.bundle.protocol == 772;
        const auto key = "circuit:c1";
        using M = BossMutation;
        BossBars bars;
        const auto read = [&](Field field, std::string name) {
            return h.wire.system_chat(view::boss_query({field, std::move(name)}, bars, bars.order(), modern));
        };
        require(got[2] == read(Field::list, {}), "empty at the earlier admission");
        require(bars.apply({key, M::Create{{"First"}}}) && got[4] == read(Field::maximum, key), "initial maximum");
        require(bars.apply({key, M::Value{234}}) && got[6] == read(Field::value, key), "value above the maximum");
        require(got[7] == h.wire.system_chat(view::boss_failure(BossError::duplicate, {key, M::Create{{"Other"}}}, modern))
                && got[8] == h.wire.system_chat(protocol::nbt::text("Alice has 1 [Count]")), "read after rejection");
        constexpr std::array<std::string_view, 2> ids{"circuit:ao", "circuit:c1"};
        require(bars.apply({"circuit:ao", M::Create{{"Second"}}}) && got[10] == read(Field::list, {}) &&
                got[11] == h.wire.suggestions(27, 13, 3, ids), "list order and lexical completion order differ");
        require(bars.apply({key, M::Visible{false}}) && got[13] == read(Field::visible, key), "hidden bar remains readable");
        require(bars.apply({key, M::Remove{}}) && got[15] == read(Field::maximum, key) &&
                got[16] == h.wire.suggestions(28, 12, 8, std::span{ids}.first(1)), "removed id is unavailable");
        h.sessions.publish(*closed, h.out);
        h.engine->advance({});
        h.sessions.publish(*h.engine, h.out);
        h.out.flush();
        require(h.selected(channels).empty(), "no duplicate on repeated publication or ordinary closure");
    }
}

CIRCUIT_TEST("boss players reads use online membership while hidden and remain private across reconnects") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        auto peer = h.network.connect(h.bundle.protocol);
        const auto observer = peer->id();
        h.network.admit({peer, {protocol::Uuid{1,6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.tick();
        h.command(R"(bossbar add a "A")");
        h.command("bossbar set a visible false");
        h.command("bossbar set a players @a");
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(observer, offset, {});
        const auto channels = std::vector{h.packet("system_chat"), h.packet("command_suggestions"), h.packet("boss_event")};
        const auto read = [&] {
            const auto before = h.queue.next_admission();
            h.command("bossbar get a players");
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            const auto frames = h.selected(channels);
            require(h.queue.next_admission() == before && frames.size() == 1, "immediate read without writes");
            return feedback(frames.front());
        };
        const auto both = read();
        const auto& args = both.find("with")->items();
        const auto& names = args.at(2).find("extra")->items();
        require(args.at(1).find("")->integer() == 2 && names.size() == 3 &&
                names[0].find("text")->text() == "Alice" && names[2].find("text")->text() == "bob" &&
                h.selected(observer, offset, channels).empty(), "only the issuer receives the online names");
        h.network.leave(observer);
        h.tick();
        h.selected({});
        const auto one = read();
        require(one.find("with")->items()[2].find("text")->text() == "Alice" &&
                h.engine->boss_snapshot().image().entries.front().second.players.size() == 2, "offline entry is retained");
        const auto stale = h.id;
        h.command("bossbar set a value 5");
        h.command("bossbar get a value");
        h.network.leave(stale);
        h.join();
        h.read = 0;
        h.tick();
        require(h.id.slot == stale.slot && h.id.generation != stale.generation && h.selected(channels).empty(),
                "no receipt or read leaks to a reused id");
        require(read() == one, "the returning member is visible");
    }
}

CIRCUIT_TEST("boss selectors change only matched viewers and distinguish unknown scores from an empty audience") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules, nullptr, 0, true);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        const auto bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{1, 6}.text(), "bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.network.receive(bob, h.play("move_player_pos_rot").f64(1.5).f64(0).f64(0.5).f32(90).f32(0).u8(1).take());
        h.command(R"(bossbar add lane:clock "Meter")");
        h.tick();
        h.tick();
        std::size_t offset{};
        h.selected({});
        h.selected(bob, offset, {});
        const std::vector channel{h.packet("boss_event"), h.packet("system_chat")};
        const auto bar = [&] { return h.engine->boss_snapshot().image().entries.front().second; };
        const auto names = [](const Bytes& response) {
            const auto message = feedback(response);
            const auto& list = message.find("with")->items().at(2).find("extra")->items();
            return std::pair{list.at(0).find("text")->text(), list.at(2).find("text")->text()};
        };
        h.command("bossbar set lane:clock players @a[sort=furthest,limit=2]");
        h.command("bossbar get lane:clock players");
        h.tick();
        const auto first = h.selected(channel);
        const auto second = h.selected(bob, offset, channel);
        require(first.size() == 3 && second.size() == 1 && first.front() == second.front(),
                "both targets see the same bar, only the issuer reads the confirmation and query");
        const auto set = names(first[1]), get = names(first[2]);
        require(set.first == "bob" && set.second == "Alice" && get.first == "Alice" && get.second == "bob",
                "the selector controls the write confirmation and the roster controls the subsequent read");
        const auto old = bar();
        const auto next = h.queue.next_admission();
        h.command("bossbar set lane:clock players @a[limit=0]");
        h.tick();
        const auto rejected = h.selected(channel);
        require(rejected.size() == 2 && h.selected(bob, offset, channel).empty() && bar() == old &&
                h.queue.next_admission() == next, "invalid selector sends the error and cursor but admits no write");
        h.command("scoreboard objectives add Count dummy");
        h.command("scoreboard players set bob Count 1");
        h.command("bossbar set lane:clock players @a[scores={Count=1}]");
        h.tick();
        require(bar() == old && h.selected(bob, offset, channel).empty() && h.selected(channel).size() == 3,
                "an earlier unconfirmed score cannot clear or partially replace persistent membership");
        h.command("bossbar set lane:clock players @a[scores={Count=1}]");
        h.tick();
        require(h.selected(channel).size() == 2 && h.selected(bob, offset, channel).empty() &&
                bar().players == std::vector<PlayerKey>{{1, 6}}, "published scores leave just Bob without resending his bar");
        h.command("bossbar set lane:clock players @a[name=Bob]");
        h.tick();
        require(h.selected(channel).size() == 1 && h.selected(bob, offset, channel).size() == 1 && bar().players.empty(),
                "no exact name match clears the audience, with no extra frame for Alice");
    }
}

CIRCUIT_TEST("querying a restored list uses the retained bucket order and exposes no ids to ineligible sessions") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.command(R"(bossbar add circuit:c1 "First")");
        h.command(R"(bossbar add circuit:ao "Second")");
        h.tick();
        const auto saved = h.engine->dump();
        require(saved.bossbars.image().order.has_value(), "world carries a non-lexical tie");
        BossBars bars;
        require(bars.restore(saved.bossbars.image()).has_value(), "valid restored table");
        const auto answer = h.wire.system_chat(view::boss_query({Field::list, {}}, bars, bars.order(), h.bundle.protocol == 772));
        const auto check = [&](Host& client, bool authorized) {
            client.join();
            client.tick();
            client.selected({});
            const auto next = client.queue.next_admission();
            client.command("bossbar list");
            complete(client, 92, "/bossbar get ");
            client.sessions.process(client.network, client.out, *client.engine);
            client.out.flush();
            const auto frames = client.selected({client.packet("system_chat"), client.packet("command_suggestions")});
            require(client.queue.next_admission() == next, "no state-changing admission");
            constexpr std::array<std::string_view, 2> choices{"circuit:ao", "circuit:c1"};
            if (authorized)
                require(frames == Frames{answer, client.wire.suggestions(92, 13, 0, choices)}, "table and lexical orders");
            else {
                require(std::ranges::find(frames, answer) == frames.end() &&
                        std::ranges::find(frames, client.wire.suggestions(92, 13, 0, choices)) == frames.end(),
                        "no restored names leak");
                for (const auto& frame : frames)
                    if (protocol::open_packet(frame)->id == client.packet("command_suggestions"))
                        require(frame == client.wire.suggestions(92, 0, 0, {}), "empty range for denied suggestion");
            }
        };
        Host current(id, portal_rules, &saved, 0, true);
        check(current, true);
        Host plain(id, portal_rules, &saved);
        check(plain, false);
        Host old(id, player_rules, nullptr, 0, true);
        check(old, false);
        Host recording(id, portal_rules, nullptr, 0, true, {}, false, 2, false, runtime::server_engine_factory(),
                       std::numeric_limits<std::size_t>::max(), view::ChunkProjection::first_generation);
        check(recording, false);
        bool rejected{};
        try {
            Host incompatible(id, portal_rules, &saved, 0, true, {}, false, 2, false, runtime::server_engine_factory(),
                              std::numeric_limits<std::size_t>::max(), view::ChunkProjection::first_generation);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        require(rejected, "first generation must reject a restored world with boss bars");
    }
}

CIRCUIT_TEST("queued boss reads share the score and completion budget and release it after the verdict") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.selected({});
        h.command(R"(bossbar add a "First")");
        // A turn answers few completions, so commands take the other slots.
        constexpr int capacity = 4096, completions = 4, values = capacity - completions;
        for (int i = 0; i < values; ++i) h.command("bossbar get a value");
        for (int i = 0; i < completions; ++i) complete(h, i, "/bossbar get ");
        h.command("bossbar list");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto channels = std::vector{h.packet("system_chat"), h.packet("command_suggestions")};
        require(h.selected(channels) == Frames{h.wire.system_chat(
                    protocol::nbt::colored_text("Too many pending boss bar requests", "red"))},
                "the last read is refused without requesting a write");
        h.tick();
        const auto replies = h.selected(channels);
        require(replies.size() == capacity + 1 && std::ranges::all_of(std::span{replies}.subspan(1, values), [](const auto& reply) {
                    return feedback(reply).find("translate")->text() == "commands.bossbar.get.value";
                }), "every earlier read follows creation");
        constexpr std::array<std::string_view, 1> names{"minecraft:a"};
        for (int n = 0; n < completions; ++n)
            require(replies[values + 1 + n] == h.wire.suggestions(n, 13, 0, names), "unchanged transaction order");
        h.command("bossbar list");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto now = h.selected(channels);
        require(now.size() == 1 && feedback(now.front()).find("translate")->text() == "commands.bossbar.list.bars.some",
                "budget available immediately");
    }
}

CIRCUIT_TEST("boss field suggestions distinguish get from set and do not disclose whether a bar exists") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        Host h(id, portal_rules, nullptr, 0, true);
        h.join();
        h.tick();
        h.selected({});
        h.command(R"(bossbar add lane:clock "Clock")");
        complete(h, 751, "/bossbar set  ");
        complete(h, 756, "/bossbar set lane:clock ");
        complete(h, 757, "/bossbar get lane:clock ");
        complete(h, 759, "/bossbar set missing:bar ");
        complete(h, 760, "/bossbar set lane:clock s");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const std::vector filter{h.packet("command_suggestions")};
        require(h.selected(filter).empty(), "wait behind a pending change");
        h.tick();
        constexpr std::array<std::string_view, 7> fields{"color", "max", "name", "players", "style", "value", "visible"};
        constexpr std::array<std::string_view, 4> reads{"max", "players", "value", "visible"};
        require(h.selected(filter) == Frames{h.wire.suggestions(751, 14, 0, fields), h.wire.suggestions(756, 24, 0, fields),
                                             h.wire.suggestions(757, 24, 0, reads), h.wire.suggestions(759, 25, 0, fields),
                                             h.wire.suggestions(760, 24, 1, std::span{fields}.subspan(4, 1))},
                "field lists depend on the verb and typed prefix");
        const auto next = h.queue.next_admission();
        complete(h, 761, "/bossbar remove lane:clock ");
        complete(h, 762, "/bossbar set lane:clock style");
        complete(h, 763, "bossbar get lane:clock n");
        complete(h, 764, "/bossbar set bad!id ");
        complete(h, 765, "/bossbar get " + std::string(257, 'a') + " ");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const auto frames = h.selected(filter);
        require(frames.size() == 5 && h.queue.next_admission() == next, "bounded read-only handling");
        for (int i = 0; i < 4; ++i)
            require(frames[i] == h.wire.suggestions(761 + i, 0, 0, {}), "no missing or invalid field becomes an id");
        // Official servers of both versions suggest fields for an id of 257 letters.
        require(frames[4] == h.wire.suggestions(765, 271, 0, reads), "a long id is still an id");
    }
}
} // namespace
} // namespace circuit::test::avatar
