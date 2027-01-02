// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../app/console.hpp"
#include "../../src/view/command_echo.hpp"
#include "../../src/view/command_feedback.hpp"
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

CIRCUIT_TEST("a data pack login reserves the name binding and caches only admitted names") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        auto data = std::make_shared<server::ServerData>();
        data->registries = *server::synced_registries(bundle.protocol);
        data->packs.emplace();
        auto book = std::make_shared<server::access::Book>();
        Vec3 home = spawn;
        Host h(game, portal_rules, nullptr, 0, false, data, false, 2, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, book, {},
               [&](view::Sessions::Config& config) { config.spawn = [&](const auto&) { return home; }; });
        const auto attempt = [&](std::size_t room) {
            h.queue = CommandQueue(room);
            h.join();
            h.sessions.process(h.network, h.out, *h.engine);
            h.out.flush();
            return h.network.delivered(h.id).kicked;
        };
        require(attempt(4) == "The server is busy" && !h.queue.size() && !book->known("Alice", {}),
                "no partial admission when only the name would overflow");
        home.y = 5000;
        require(attempt(5) == "Invalid session spawn" && !h.queue.size() && !book->known("Alice", {}),
                "a failed landing does not teach offline commands the name");
        home = spawn;
        require(!attempt(5) && h.queue.size() == 5 && h.sessions.find(h.id) && book->known("Alice", {}),
                "the complete join fits");
    }
}

CIRCUIT_TEST("only a verified or local operator can bypass the whitelist and player limit") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool local : {false, true}) {
        auto book = std::make_shared<server::access::Book>();
        server::access::Lists lists;
        lists.operators[{1, 5}] = {"Alice", 4, true};
        require(book->commit(server::access::File::operators, lists).has_value(), "operator with a reserved slot");
        book->configure(true, {});
        Host h(game, portal_rules, nullptr, 0, false, {}, false, 0, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, book, {},
               [local](view::Sessions::Config& config) { config.local_operators = local; });
        h.join();
        h.tick();
        if (local) {
            require(h.sessions.find(h.id), "loopback operator gets both exemptions");
            continue;
        }
        require(h.network.delivered(h.id).kicked == "translate:multiplayer.disconnect.not_whitelisted",
                "the operator entry alone is insufficient");
        lists.allowed[{1, 5}] = "Alice";
        require(book->commit(server::access::File::allowed, lists).has_value(), "explicitly listed");
        h.join();
        h.tick();
        require(h.network.delivered(h.id).kicked == "translate:multiplayer.disconnect.server_full",
                "whitelist membership grants no reserved slot");
        const auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{1, 5}.text(), "Alice", true, {}}, "en_us", 2, 127, 1});
        h.tick();
        require(h.sessions.find(peer->id()), "verified operator gets the reserved slot");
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
        h.command("whitelist add Alice");
        h.command("whitelist on");
        h.command("whitelist remove Bob");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(book->entries().whitelist && book->entries().allowed.size() == 1 &&
                h.sessions.find(h.id) && !h.sessions.find(other->id()), "Alice remains and Bob leaves");
        h.sessions.console_admin("whitelist off", h.out);
        h.sessions.console_admin("deop Alice", h.out);
        h.command("op Alice");
        h.sessions.process(h.network, h.out, *h.engine);
        require(!book->level({1, 5}) && h.sessions.find(h.id), "revocation applies at the next command");
    }
}
struct Listed {
    std::shared_ptr<server::access::Book> book = std::make_shared<server::access::Book>();
    Host h;
    net::ConnId bob;
    explicit Listed(const char* game, bool enforce = true, std::shared_ptr<const view::CommandHelp> help = {})
        : h(game, contracts::portal_rules, nullptr, 0, false, {}, false, 3, false, runtime::server_engine_factory(),
            std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, std::move(help), {}, book, {},
            [enforce](view::Sessions::Config& config) {
                config.enforce_whitelist = enforce;
                config.spawn_protection = 5;
            }) {
        h.join();
        const auto peer = h.network.connect(h.bundle.protocol);
        bob = peer->id();
        h.network.admit({peer, {protocol::Uuid{1, 6}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(bob, h.play("accept_teleportation").varint(1).take());
        h.tick();
    }
    void say(std::string_view line) {
        h.sessions.console_admin(line, h.out);
        h.out.flush();
    }
    bool here(net::ConnId id) const { return h.sessions.find(id) != nullptr; }
};

CIRCUIT_TEST("operator clock changes and completed saves reach other operators but queries and save progress stay private") {
    using namespace view::command_feedback;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const auto menu = view::operator_menu(bundle, 1, true, true, {.administration = true, .operations = true});
        Listed s(game, false, menu.help);
        auto& h = s.h;
        s.say("op Alice");
        s.say("op Bob");
        std::size_t read{};
        const std::vector<int> chat{h.packet("system_chat")};
        h.selected({});
        h.selected(s.bob, read, {});
        const auto author = display_player({1, 5}, "Alice", bundle.protocol == 772);
        std::vector<Bytes> expected;
        for (auto key : {"commands.tick.status.frozen", "commands.tick.status.running", "commands.tick.rate.success",
                         "commands.save.disabled", "commands.save.enabled", "commands.save.success"}) {
            const auto line = translated(key, std::string_view(key) == "commands.tick.rate.success" ? strings({"17.0"}) : Tag{});
            h.sessions.control_feedback(h.id, line, h.out);
            expected.push_back(h.wire.system_chat(view::operator_line(author, line)));
        }
        h.sessions.control_reply(h.id, translated("commands.tick.status.running"), h.out);
        h.sessions.control_feedback(h.id, translated("commands.save.saving"), h.out);
        h.out.flush();
        require(h.selected(chat).size() == expected.size() + 2 && h.selected(s.bob, read, chat) == expected,
                "one reply per change, attributed to the caller");
        // What the console did is told to every operator alike.
        const auto frozen = translated("commands.tick.status.frozen");
        const std::vector<Bytes> news{h.wire.system_chat(view::operator_line(Tag::string("Server"), frozen))};
        h.sessions.server_feedback(frozen, h.out);
        h.out.flush();
        require(h.selected(chat) == news && h.selected(s.bob, read, chat) == news, "news of the server");
        s.say("deop Bob");
        h.out.flush();
        (void)h.selected(chat);
        (void)h.selected(s.bob, read, chat);
        h.sessions.server_feedback(frozen, h.out);
        h.out.flush();
        require(h.selected(chat) == news && h.selected(s.bob, read, chat).empty(), "for operators alone");
        s.say("op Bob");
        h.out.flush();
        (void)h.selected(chat);
        (void)h.selected(s.bob, read, chat);
        h.command("gamerule sendCommandFeedback false");
        h.tick();
        h.sessions.control_feedback(h.id, translated("commands.save.success"), h.out);
        h.sessions.server_feedback(frozen, h.out);
        h.out.flush();
        require(h.selected(chat).empty() && h.selected(s.bob, read, chat).empty(), "feedback disabled for both");
    }
}

CIRCUIT_TEST("the idle timeout follows each player and removes a departed player from the roster") {
    using namespace std::chrono_literals;
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool disable : {false, true}) {
        Listed s(game);
        auto& h = s.h;
        s.say("setidletimeout 1");
        h.selected({});
        const auto poll = [&](std::chrono::seconds elapsed) {
            h.sessions.process(h.network, h.out, *h.engine, {}, view::Sessions::Clock::time_point{} + elapsed);
            h.out.flush();
        };
        h.move(.75);
        poll(59s);
        require(s.here(h.id) && s.here(s.bob), "both players are within the minute");
        if (disable) s.say("setidletimeout 0");
        poll(61s);
        const auto removed = h.selected({h.packet("player_info_remove")});
        require(s.here(h.id), "the player who moved stays");
        if (disable) require(s.here(s.bob) && removed.empty(), "disabling the limit takes effect immediately");
        else require(!s.here(s.bob) && h.network.delivered(s.bob).kicked == "translate:multiplayer.disconnect.idling" &&
                     removed == std::vector<Bytes>{h.wire.player_info_remove({{1, 6}})}, "only the inactive player leaves");
    }
}

CIRCUIT_TEST("a turn that takes long throws out nobody, a silent player still leaves") {
    Listed s("java-1.21.8");
    auto& h = s.h;
    const auto poll = [&](int second) {
        h.sessions.process(h.network, h.out, *h.engine, {}, view::Sessions::Clock::time_point{} + std::chrono::seconds(second));
        h.out.flush();
    };
    for (int t = 1; t <= 12; ++t) poll(t);
    poll(72);
    require(s.here(h.id) && s.here(s.bob), "nobody could answer during the long turn");
    int t = 73;
    while (t < 150 && s.here(h.id)) poll(t++);
    // The question is asked after the long turn and waits 15 seconds (join/latency).
    require(t > 85 && t < 92 && h.network.delivered(h.id).kicked == "translate:disconnect.timeout",
            std::format("the silent player leaves a quarter of a minute after the question, not at {}", t));
}

CIRCUIT_TEST("enforce-whitelist removes every unlisted player, operators too, on the recorded commands") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (auto command : {"whitelist on", "whitelist remove Bob", "deop Bob", "whitelist reload"}) {
            Listed s(game);
            for (auto line : {"op Alice", "op Bob", "whitelist add Bob"}) s.say(line);
            require(s.here(s.h.id) && s.here(s.bob), "adding someone removes nobody");
            s.say(command);
            require(!s.here(s.h.id) && s.h.network.delivered(s.h.id).kicked == "translate:multiplayer.disconnect.not_whitelisted",
                    std::string(command) + " removes the unlisted operator, even while the whitelist is off");
            require(s.here(s.bob) == (std::string_view(command) != "whitelist remove Bob"), "a listed player stays");
        }
        Listed calm(game, false);
        calm.say("whitelist on");
        require(calm.here(calm.h.id) && calm.here(calm.bob), "without enforcement nobody leaves");
    }
}

CIRCUIT_TEST("only operators change blocks around the world spawn once there is an operator") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Listed s(game);
        const auto dig = [&](net::ConnId id, int x, int z) {
            const auto before = s.h.engine->block(contracts::DimensionId::overworld, {x, -1, z});
            s.h.network.receive(id, s.h.play("player_action").varint(0).position({x, -1, z}).u8(1).varint(1).take());
            s.h.tick();
            return s.h.engine->block(contracts::DimensionId::overworld, {x, -1, z}) != before;
        };
        s.h.tick({SetWorldSpawn{{6, 0, 0}, 0}, contracts::PlayerMode{{1, 5}, 1}, contracts::PlayerMode{{1, 6}, 1}});
        s.h.tick();
        require(dig(s.bob, 1, 0), "open without operators");
        s.say("op Alice");
        require(!dig(s.bob, 1, 1) && dig(s.bob, 0, 0), "the square reaches exactly its radius");
        require(dig(s.h.id, 1, 1), "an operator works inside");
        s.say("deop Alice");
        require(dig(s.bob, 2, 1), "open again after the last operator");
    }
}

CIRCUIT_TEST("item use obeys the protected spawn at the traced cell") {
    using namespace gameplay;
    constexpr contracts::PlayerKey bob{1, 6};
    constexpr BlockPos feet{0, 0, 0}, floor{0, -1, 0};
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Listed s(game);
        s.h.tick({contracts::PlayerMode{{1, 5}, 0}, contracts::PlayerMode{bob, 0}});
        s.say("op Alice");
        const auto at = [&](BlockPos p) { return s.h.engine->block(contracts::DimensionId::overworld, p).value(); };
        // Everyone looks straight down; Bob and Alice stand on one column.
        const auto use = [&](net::ConnId id, contracts::PlayerKey who, std::uint16_t item, int center, std::vector<CommandBody> scene) {
            scene.push_back(SetWorldSpawn{{center, 0, 0}, 0});
            scene.push_back(contracts::SetPlayerSlot{who, 36, {item, 1}});
            s.h.tick(std::move(scene));
            s.h.tick();
            s.h.network.receive(id, s.h.play("use_item").varint(0).varint(1).f32(0).f32(90).take());
            s.h.tick();
            return s.h.engine->player(who)->slots[36].item;
        };
        const std::vector<CommandBody> dry{place(feet, blocks::air()), place(floor, blocks::stone())},
            wet{place(feet, blocks::air()), place(floor, blocks::water_source())};
        for (const auto item : {items::water_bucket, items::lava_bucket}) {
            require(use(s.bob, bob, item, 5, dry) == item && at(feet).is_air(), "nothing is poured inside");
            require(use(s.bob, bob, item, 6, dry) == items::bucket && !at(feet).is_air(), "one block further it is");
            require(use(s.h.id, {1, 5}, item, 5, dry) == items::bucket && !at(feet).is_air(), "an operator pours inside");
        }
        require(use(s.bob, bob, items::bucket, 5, wet) == items::bucket && at(floor) == blocks::water_source(), "nothing is scooped inside");
        require(use(s.bob, bob, items::glass_bottle, 5, wet) == items::glass_bottle, "no bottle is filled inside");
        require(use(s.bob, bob, items::glass_bottle, 6, wet) != items::glass_bottle, "outside it is");
        require(use(s.bob, bob, items::bucket, 6, wet) == items::water_bucket && at(floor).is_air(), "and the source is scooped");
    }
}
CIRCUIT_TEST("a hardcore player respawns in the old mode, then becomes a spectator, and stays hard") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const contracts::HostRules rules{.hardcore = true, .size = 50};
        Host h(game, contracts::portal_rules, nullptr, 0, false, {}, false, 3, false, runtime::server_engine_factory(),
               std::numeric_limits<std::size_t>::max(), view::ChunkProjection::current, {}, {}, {}, {},
               [&](view::Sessions::Config& config) {
                   config.host_rules = rules;
                   config.motd = "hard";
                   config.difficulty = 3;
               });
        h.join();
        h.tick({contracts::SetHostRules{rules}, contracts::PlayerMode{player, 0}});
        const auto login = h.selected({h.packet("login"), h.packet("initialize_border")});
        require(login.size() == 2 && login[0].at(5) == std::byte{1} && login[1] == h.wire.initialize_border({}, 50),
                "the login flag and the bound of portals");
        h.tick();
        h.selected({});
        h.queue.admit(PlayerHurt{player, 100, static_cast<std::uint8_t>(Harm::kill)}).value();
        h.tick();
        h.selected({});
        h.input(h.play("client_command").varint(0).take());
        h.tick();
        const auto seen = h.selected({h.packet("respawn"), h.packet("game_event")});
        require(seen.size() >= 2 && protocol::open_packet(seen.front())->id == h.packet("respawn") &&
                seen.back() == h.wire.game_event(3, 3), "the mode changes after the respawn");
        require(h.engine->player(player)->avatar->game_mode == 3 && h.sessions.find(h.id)->profile.game_mode == 3, "spectator");
    }
}
} // namespace
} // namespace circuit::test::avatar
