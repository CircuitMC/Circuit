// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../app/console.hpp"
#include "../../src/view/command_help.hpp"
#include "../../src/server/access.hpp"

namespace circuit::test::avatar {
namespace {
CIRCUIT_TEST("manual checkpoints and save toggles share the same exact console grammar") {
    using circuit::app::Console;
    using C = circuit::app::ConsoleCommand;
    require(Console::parse("save-off") == C{C::save_off} && Console::parse("/save-on") == C{C::save_on},
            "automatic save controls");
    require(Console::parse("save-all flush") == C{C::save} && Console::parse("save-off now") == C{C::invalid},
            "no trailing argument");
    require(Console::parse("tick rate 17") == C{C::rate, 0, 17} &&
            Console::parse("tick step 2s") == C{C::step, 40}, "clock parsing");
}

CIRCUIT_TEST("command help and declarations share the permission-filtered tree") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules);
        for (std::uint8_t level = 0; level <= 4; ++level) {
            const auto menu = view::operator_menu(h.bundle, {}, true, true,
                {.transfer = true, .administration = true, .permission = level});
            require(menu.help && view::command_usage(*menu.help, "list") &&
                    view::command_usage(*menu.help, "msg"), "public command roots");
            for (auto command : {"ban", "op", "deop", "pardon", "kick", "whitelist", "transfer"}) {
                require(view::command_usage(*menu.help, command).has_value() == (level >= 3), "management visibility");
            }
            require(view::command_usage(*menu.help, "gamemode").has_value() == (level >= 2), "gameplay visibility");
            require(view::command_usage(*menu.help, "tick").has_value() == (level >= 3) &&
                    view::command_usage(*menu.help, "save-off").has_value() == (level == 4) &&
                    view::command_usage(*menu.help, "stop").has_value() == (level == 4), "owner controls");
            if (level >= 3)
                require(view::command_usage(*menu.help, "ban") == std::vector<std::string>{"/ban <targets> [<reason>]"},
                        "observed ban arguments");
        }
    }
}

CIRCUIT_TEST("console operator edits take effect immediately and removing a whitelist exemption closes only that peer") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        auto book = std::make_shared<server::access::Book>();
        Host h(game, player_rules, nullptr, 0, false, {}, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, book);
        h.join();
        const auto other = h.network.connect(h.bundle.protocol);
        h.network.admit({other, {protocol::Uuid{1, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(other->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.command("op Alice");
        h.sessions.process(h.network, h.out, *h.engine);
        require(!book->level({1, 5}), "unprivileged player cannot issue operator commands");
        h.sessions.console_admin("op Alice", h.out);
        require(book->level({1, 5}) == 4, "console can assign an operator");
        h.command("whitelist add Bob");
        h.command("whitelist on");
        h.command("whitelist remove Bob");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(book->entries().whitelist && book->entries().allowed.empty() &&
                h.sessions.find(h.id) && !h.sessions.find(other->id()), "operator remains and Bob leaves");
        h.sessions.console_admin("whitelist off", h.out);
        h.sessions.console_admin("deop Alice", h.out);
        h.command("op Alice");
        h.sessions.process(h.network, h.out, *h.engine);
        require(!book->level({1, 5}) && h.sessions.find(h.id), "revocation applies at the next command");
    }
}
} // namespace
} // namespace circuit::test::avatar
