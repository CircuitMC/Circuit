// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("local directory replies use the operator roster and one immutable declaration") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Host h(version, portal_rules);
        view::Sessions::Config config{20, 2, 1, 64, 1000, start};
        const auto menu = view::operator_menu(h.bundle, 2, true);
        config.allow_local_commands = true;
        config.hide_online_players = true;
        config.local_command_tree = h.out.share(menu.packet);
        config.command_help = menu.help;
        view::Sessions sessions(h.bundle, std::move(config), h.queue);
        sessions.restore(h.engine->dump());
        const auto step = [&] {
            sessions.process(h.network, h.out, *h.engine);
            sessions.prepare_tick(*h.engine);
            h.engine->advance(h.queue.drain());
            sessions.publish(*h.engine, h.out);
            h.out.flush();
        };
        const auto join = [&](std::string uuid, std::string name) {
            const auto peer = h.network.connect(h.bundle.protocol);
            h.network.admit({peer, {std::move(uuid), std::move(name), false, {}}, "en_us", 2, 127, 1});
            h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
            return peer->id();
        };
        h.id = join("40f5db53-a47a-33ee-b1f6-db0e20deded4", "alice");
        constexpr auto bob = "8e289159-2034-3a16-96b9-9fa637848b3b";
        const auto old = join(bob, "bob");
        const auto carol = join("f88bed65-b990-367d-b3e9-47d677a8dda4", "carol");
        step();
        require(h.selected({h.packet("commands")}) == std::vector<Bytes>{menu.packet}, "same declared tree");
        std::size_t seen{};
        h.selected(carol, seen, {});
        const auto read = [&](std::string_view command, protocol::Writer& trace) {
            const auto first = h.queue.next_admission();
            h.command(command);
            sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            require(first == h.queue.next_admission() && !h.queue.size(), "no gameplay or history entries");
            require(h.selected(carol, seen, {h.packet("system_chat")}).empty(), "only the sender");
            auto messages = h.selected({h.packet("system_chat")});
            for (const auto& body : messages)
                trace.i32(static_cast<std::int32_t>(body.size())).raw(body);
            return messages;
        };

        // Real offline command responses, length-prefixed in command order.
        protocol::Writer roster;
        for (auto command : {"list", "list uuids", "list ", "list xx", "list uuids x"}) read(command, roster);
        h.network.leave(old);
        step();
        h.selected({});
        h.selected(carol, seen, {});
        read("list", roster);
        const auto fresh = join(bob, "bob");
        require(old.slot == fresh.slot && old.generation != fresh.generation, "reuse the departing player's slot");
        step();
        h.selected({});
        h.selected(carol, seen, {});
        read("list uuids", roster);
        require(storage::sha256_hex(roster.take()) == (h.bundle.protocol == 769
            ? "e6d40e77f3c3df43685bdca5d141faa7ac2f5c401f15efb181b365d348d7b622"
            : "6586c9c6f869b888a65d21191ecbed693e22d38fb2aacfa78433f742d1234e73"), "player order, names, identifiers, separators and syntax errors");

        protocol::Writer usage;
        for (auto command : {"help help", "help list", "help list uuids", "help gamemode creative", "help gamemode",
                             "help weather", "help weather clear", "help time", "help tp", "help teleport",
                             "help list xx", "help circuit-not-a-command", "help /list"})
            read(command, usage);
        require(storage::sha256_hex(usage.take()) == (h.bundle.protocol == 769
            ? "04b232a17c3f9e36ac365b7a1d6e7ef18c9c45dfa387f06dbe3a716c63564948"
            : "1d6255468545f30e120f7ea155759f2a634b480cb4b9b60c65ed42594d06f145"), "usage for matching branches, aliases, invalid roots and a trailing argument");

        // Project the observed usage onto this tree. Fill, setblock and
        // the two scoreboard branches intentionally omit unsupported tails.
        protocol::Writer projected;
        const auto roots = read("help", projected);
        std::vector<Bytes> expected;
        const auto lines = command_usage(*menu.help, "").value();
        for (const auto& line : lines) expected.push_back(h.wire.system_chat(protocol::nbt::Tag::string(line)));
        require(roots == expected, "every visible root, no extras");
        read("help scoreboard", projected);
        require(storage::sha256_hex(projected.take()) == (h.bundle.protocol == 769
            ? "7c4c2b9b15bd8e4a3e11171d3022a3aa81cfafedac6f5290239ab84593efd051"
            : "58a3bcf80f82be79a4f93bdc344213e72cf323d1373cde3915f4aa1f47a196c9"), "projected top-level help and scoreboard usage");
    }
}

CIRCUIT_TEST("embedded sessions without a published operator menu keep private commands unavailable") {
    for (const bool allowed : {false, true}) {
        Host h("java-1.21.8", portal_rules, nullptr, 1, allowed);
        h.join();
        h.tick();
        h.selected({});
        const auto first = h.queue.next_admission();
        for (auto text : {"list", "list uuids", "help", "help list"}) h.command(text);
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(h.selected({h.packet("system_chat")}).empty() && h.queue.next_admission() == first, "unchanged host");
    }
}

CIRCUIT_TEST("a cached operator menu cannot grant local command privileges") {
    Host h("java-1.21.8", portal_rules);
    view::Sessions::Config config{20, 2, 1, 64, 1000, start};
    const auto menu = view::operator_menu(h.bundle, 2, true);
    config.allow_local_commands = false;
    config.local_command_tree = h.out.share(menu.packet);
    config.command_help = menu.help;
    view::Sessions sessions(h.bundle, std::move(config), h.queue);
    sessions.restore(h.engine->dump());
    h.join();
    sessions.process(h.network, h.out, *h.engine);
    sessions.prepare_tick(*h.engine);
    h.engine->advance(h.queue.drain());
    sessions.publish(*h.engine, h.out);
    h.out.flush();
    require(h.selected({h.packet("commands")}) == std::vector<Bytes>{h.wire.empty_commands()}, "no privileged tree");
    for (auto command : {"help", "help tp", "list", "list uuids"}) h.command(command);
    sessions.process(h.network, h.out, *h.engine);
    h.out.flush();
    require(h.selected({h.packet("system_chat")}).empty(), "no hidden commands or player details");
}

} // namespace
} // namespace circuit::test::avatar
