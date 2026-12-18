// SPDX-License-Identifier: AGPL-3.0-only
#include "../../app/console.hpp"
#include "avatar_fixture.hpp"
#include <unistd.h>

namespace {
using namespace circuit;
using namespace circuit::test;

CIRCUIT_TEST("console score lines preserve literal components and remain separate from tick controls") {
    int pipe[2];
    require(::pipe(pipe) == 0, "make console");
    const auto send = [&](const std::string& text) {
        require(::write(pipe[1], text.data(), text.size()) == static_cast<ssize_t>(text.size()), "write console");
    };
    app::Console console(pipe[0]);
    const std::string literal = R"(scoreboard objectives add A dummy {"text":"two  words"})";
    send("  /" + literal + "\r\ntick query\n");
    const auto input = console.next();
    require(input && !input->clock() && input->kind == app::ConsoleCommand::scoreboard &&
            input->text == literal && console.next(false) == app::ConsoleCommand::query, "one intact component");
    send("//scoreboard players list\nscoreboardx players list\n");
    require(console.next() == app::ConsoleCommand::invalid && console.next() == app::ConsoleCommand::invalid,
            "exact root and one optional slash");
    const std::string boundary = "scoreboard " + std::string(1013, 'x');
    send(boundary + "\n" + boundary + "a\n");
    require(console.next()->text == boundary && console.next() == app::ConsoleCommand::too_long, "independent byte budget");
    send("scoreboard players list");
    ::close(pipe[1]);
    require(!console.next() && console.next()->text == "scoreboard players list" && !console.next(), "final line at EOF");
    ::close(pipe[0]);
}

CIRCUIT_TEST("trusted score requests use the sole mutation queue without granting player permissions") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            WorldDump initial;
            initial.entity_namespace = avatar::ns;
            initial.next_entity_id = 1;
            auto engine = runtime::server_engine_factory()(bundle, 7, {}, &initial);
            CommandQueue queue(2);
            MemoryNetwork network;
            MemoryOutbox out{network};
            std::vector<std::string> replies;
            view::Sessions::Config options{2, 2, 1, 64, 1000, avatar::start};
            view::Sessions detached(bundle, options, queue);
            detached.console_score("scoreboard objectives add A dummy", out);
            require(!queue.size(), "no attached console");
            options.console_reply = [&](auto line) { replies.emplace_back(line); };
            view::Sessions users(bundle, options, queue);
            users.restore(initial);
            users.console_score("scoreboard objectives add A dummy", out);
            if (rules == player_rules) {
                require(!queue.size() && replies.size() == 1 && replies[0].contains("not allowed"), "v14 stays closed");
                continue;
            }
            users.console_score("scoreboard players set @s A 10", out);
            require(replies.size() == 1 && replies.back().contains("Invalid") && queue.size() == 1, "no console self");
            replies.clear();
            users.console_score("scoreboard players set Alice A 5", out);
            users.console_score("scoreboard players get Alice A", out);
            require(queue.size() == 2 && replies.empty(), "write and query are not prematurely acknowledged");
            users.console_score("scoreboard players add Alice A 4", out);
            require(replies.size() == 1 && replies[0].contains("admit"), "overflow owns no reply slot");
            engine->advance(queue.drain());
            users.publish(*engine, out);
            require(replies.size() == 4 && replies.back() == "Alice has 5 [A]", "completed requests in order");
            users.console_score("scoreboard players get Alice A", out);
            require(replies.size() == 5 && replies.back() == "Alice has 5 [A]" && !queue.size(),
                    "read-only requests never enter the command log");
            replies.clear();
            users.console_score("scoreboard players set Alice A 5", out);
            for (int i = 0; i < 4095; ++i) users.console_score("scoreboard players get Alice A", out);
            require(replies.empty(), "queries wait behind the writer");
            users.console_score("scoreboard players set Alice A 6", out);
            users.console_score("scoreboard players list", out);
            require(queue.size() == 1 && replies.size() == 2 && replies[0].contains("Too many") &&
                    replies[1] == replies[0], "pending reply bound rejects both queries and writes");
            engine->advance(queue.drain());
            users.publish(*engine, out);
            require(replies.size() == 4098 && replies.back() == "Alice has 5 [A]", "accepted replies complete once");
            auto peer = network.connect(bundle.protocol);
            network.admit({peer, {protocol::Uuid{1,5}.text(), "Alice", false, {}}, "en_us", 2, 127, 1});
            // Use an unrestricted capacity for the login and its ticket pair.
            queue = CommandQueue(256, queue.next_admission());
            users.process(network, out, *engine);
            users.prepare_tick(*engine);
            engine->advance(queue.drain());
            users.publish(*engine, out);
            server::Wire wire(bundle.protocol);
            network.receive(peer->id(), protocol::Writer().varint(wire.serverbound(protocol::State::play, "chat_command"))
                              .string("scoreboard players set Alice A 99").take());
            users.process(network, out, *engine);
            engine->advance(queue.drain());
            users.publish(*engine, out);
            require(Scoreboard::restore(engine->score_snapshot().image())->get({"Alice", "A"}) == 5,
                    "trusted input never confers permissions on an online connection");
        }
    }
}
} // namespace
