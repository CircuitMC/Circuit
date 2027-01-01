// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "../../src/view/command_error.hpp"
#include "../../src/view/command_feedback.hpp"
#include "../../src/view/command_help.hpp"
#include <circuit/storage/checkpoint.hpp>

namespace circuit::test::avatar {
namespace {

CIRCUIT_TEST("the optional offline message commands retain both full projected declaration graphs") {
    constexpr std::string_view hashes[2][4] = {
        {
            "ae60c25bdbb2fa581d790cbf4075b09c3dd830c8b6ae1944f76d132807c16dda",
            "f767b7a4f90deddbfe1cbbf62a2e9f90a7a93135eb518e40bded6d262b986c8c",
            "e82feda96961b92408a20f168eced6b890a5825372d2bbb4f64dbe8f1e2d2079",
            "b5c7f6bbd8bacf86499c0ec5b8801eae7d46d11462645db7845771e27591d805"
        }, {
            "015a34a5e09d3034f86cfece99ebb667f8411ffd03c873426c8b2090456265cf",
            "d93dd86431bd0310ddb792ee4453dfd7a6a2519563430040572770ddceeb5c7c",
            "2d2c781b1d2ebf58dee830333d51f3c0376cebe6eb069d30dbb7470bbbc297f5",
            "13b42cdf79ecc5468ae943f56a7130882acf70f7cb4e7df61d65a136b4662277"
        }
    };
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        for (auto rules : {player_rules, portal_rules}) {
            const auto& bundle = **BundleRegistry::select_for_replay(version, rules);
            for (std::optional<std::uint8_t> level : {std::optional<std::uint8_t>{}, std::optional<std::uint8_t>{2}}) {
                const auto plain = view::operator_menu(bundle, level, true);
                const auto menu = view::operator_menu(bundle, level, true, true);
                const int variant = 2 * (rules == portal_rules) + level.has_value();
                require(!message_commands(*plain.help) && message_commands(*menu.help) &&
                        storage::sha256_hex(menu.packet) == hashes[bundle.protocol == 772][variant],
                        "message parser and aliases, with optional difficulty and v15 branches");
                require(command_usage(*menu.help, "msg").value() == std::vector<std::string>{"/msg <targets> <message>"} &&
                        command_usage(*menu.help, "w").value().empty() && !command_usage(*plain.help, "say"),
                        "help follows the active menu");
            }
        }
    }
}

struct Messages {
    Host h;
    view::Sessions sessions;
    std::array<net::ConnId, 3> peers{};
    std::array<std::size_t, 3> read{};
    static constexpr std::array ids{"40f5db53-a47a-33ee-b1f6-db0e20deded4", "8e289159-2034-3a16-96b9-9fa637848b3b",
                                    "f88bed65-b990-367d-b3e9-47d677a8dda4"};
    static constexpr std::array names{"alice", "bob", "carol"};

    struct Setup {
        bool authorized{true}, enabled{true}, limited{}, verified{};
        const WorldDump* state{};
        view::ExtraCommands extra{};
    };

    Messages(const char* version, bool authorized = true, bool enabled = true, bool limited = false, bool verified = false)
        : Messages(version, Setup{authorized, enabled, limited, verified}) {}

    Messages(const char* version, Setup setup)
        : h(version, portal_rules, setup.state), sessions(h.bundle, [&] {
            view::Sessions::Config config{20, 2, 1, 64, 1000, start};
            const auto menu = view::operator_menu(h.bundle, 2, true, setup.enabled, setup.extra);
            config.allow_local_commands = setup.authorized;
            config.local_command_tree = h.out.share(menu.packet);
            config.command_help = menu.help;
            return config;
        }(), h.queue) {
        sessions.restore(h.engine->dump());
        for (unsigned i = 0; i < peers.size(); ++i) {
            auto connection = h.network.connect(h.bundle.protocol);
            peers[i] = connection->id();
            net::JoinRequest request{connection, {ids[i], names[i], setup.verified && !i, {}}, "en_us", 2, 127, 1};
            if (setup.limited && i == 1) request.registry_layout = net::RegistryLayout::minimal;
            h.network.admit(std::move(request));
            h.network.receive(peers[i], h.play("accept_teleportation").varint(1).take());
        }
        h.id = peers[0];
        sessions.process(h.network, h.out, *h.engine);
        sessions.prepare_tick(*h.engine);
        h.engine->advance(h.queue.drain());
        sessions.publish(*h.engine, h.out);
        h.out.flush();
        for (unsigned i = 0; i < peers.size(); ++i) h.selected(peers[i], read[i], {});
    }

    void visibility(unsigned i, int value) {
        h.network.receive(peers[i], h.play("client_information").string("en_us").i8(2).varint(value)
            .boolean(false).u8(127).varint(1).boolean(false).boolean(true).varint(0).take());
    }
    void pump() {
        const auto before = h.queue.next_admission();
        sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        require(before == h.queue.next_admission() && !h.queue.size(), "no world actions or retained chat messages");
    }
    std::vector<Bytes> poll(unsigned i) {
        return h.selected(peers[i], read[i], {h.packet("system_chat"), h.packet("disguised_chat"), h.packet("player_chat")});
    }
    void record(protocol::Writer& result, std::string_view command, unsigned actor = 0) {
        h.network.receive(peers[actor], h.play("chat_command").string(command).take());
        pump();
        for (unsigned i = 0; i < peers.size(); ++i) {
            const auto rows = poll(i);
            result.i32(static_cast<std::int32_t>(rows.size()));
            for (const auto& packet : rows) result.i32(static_cast<std::int32_t>(packet.size())).raw(packet);
        }
    }
    void ordinary(std::int32_t expected) {
        auto chat = h.play("chat");
        chat.string("control").i64(1).i64(88).boolean(false).varint(0).u8(0).u8(0).u8(0);
        if (h.bundle.protocol == 772) chat.u8(1);
        h.input(chat.take());
        pump();
        for (unsigned i = 0; i < peers.size(); ++i) {
            const auto rows = poll(i);
            require(rows.size() == 1, "exactly one ordinary message");
            protocol::Reader packet(rows.front());
            require(packet.varint() == h.packet("player_chat") &&
                    (h.bundle.protocol == 769 || packet.varint() == expected), "command messages leave chat indices intact");
        }
    }
};

CIRCUIT_TEST("offline message commands match the per-recipient packet sequences for three independent clients") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Messages m(version);
        const bool modern = m.h.bundle.protocol == 772;
        m.ordinary(0);

        // Original offline responses. Each input contributes one count per
        // peer in join order followed by the exact length-prefixed bodies.
        protocol::Writer delivery;
        for (auto text : {"say Message one", "me testing", "msg bob Hello there", "tell Bob Hello there",
                          "w bob Hello there", "msg @s self", "msg @a Hello all", "tell @a[name=!alice] 同时 🧭",
                          "msg @p[name=!alice] nearest", "w @a[name=carol] to one",
                          "msg bob    spaced  ", "me  motion 🧭", "msg bob unsigned"})
            m.record(delivery, text);
        require(storage::sha256_hex(delivery.take()) == (modern
            ? "0d447ea82fa81b7821d88f5498101e726d10e98af21cc3b72ca8786e9ebd8c82"
            : "06e007256d5f19b3154cc18e7601dcc1a3718074de81f4ea0f100f7e58fc76ef"), "recipient identity, order and message role");

        protocol::Writer errors;
        for (auto text : {"msg @a[name=Nobody] not here", "msg Nobody nobody", "msg @z broken", "say", "msg",
                          "msg bob", "w bob "}) m.record(errors, text);
        require(storage::sha256_hex(errors.take()) == (modern
            ? "9450e0e11e9c923060a1729afb34996f20500eec426945e030fce3c225f30290"
            : "eb983b3e55c98c23e98192d247bc3474d16d44b9d7305f021a2be50b58e7bdfa"), "failure reasons, cursor and no delivery");

        protocol::Writer selectors;
        for (auto text : {"say hello @p and @a!", "me hello @s", "msg bob to @s and @p[name=carol]",
                          "say missing @a[name=Nobody] ok"}) m.record(selectors, text);
        require(storage::sha256_hex(selectors.take()) == (modern
            ? "6ce9f2a79e793200bf71d377e0bc9d8ade9c1aa4ea0732909785c147a0f8b9be"
            : "029b2cd3d8f11932b766ceabd4bded95d31efa3f8dd88601785b4891df7e0c4d"), "individual, grouped and empty selector substitutions");

        protocol::Writer visibility;
        m.visibility(1, 1);
        m.visibility(2, 2);
        for (auto text : {"msg bob only commands", "msg carol hidden", "say visible", "me visible"})
            m.record(visibility, text);
        m.record(visibility, "msg alice disabled", 2);
        m.visibility(0, 1);
        m.visibility(1, 0);
        for (auto text : {"tell bob command-only", "say command-only", "me command-only"})
            m.record(visibility, text);
        m.visibility(0, 0);
        m.visibility(2, 0);
        m.record(visibility, "tell bob back");
        require(storage::sha256_hex(visibility.take()) == (modern
            ? "6221d575dc6749e8d91732ffe21d510d7672f259d00f1a52ff797d1e3b00fdf3"
            : "2407945886706717b2d0f27f172d2f156d3b027680ad12c39de3d7050ef1402d"), "each connection filters delivery independently of its right to send");
        m.ordinary(1);
    }
}

CIRCUIT_TEST("spaces between selector options change neither the audience nor the message") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Messages m(version);
        const auto deliver = [&](std::string_view command) {
            protocol::Writer out;
            m.record(out, command);
            return out.take();
        };
        const auto closed = deliver("tell @a[name=!alice,limit=2] hello @a[name=bob,limit=1]");
        require(deliver("tell @a[ name = !alice, limit = 2 ] hello @a[name=bob, limit=1]") == closed, "same packets");
        require(deliver("msg bob hello") != closed, "two recipients");
    }
}

CIRCUIT_TEST("message permissions do not follow the target or an inactive cached menu") {
    for (int guard = 0; guard < 3; ++guard) {
        Messages m("java-1.21.8", guard != 0, guard != 1, false, guard == 2);
        for (auto command : {"say hi", "me hello", "w carol hello", "tell bob hi", "msg @a secret"}) m.h.command(command);
        m.pump();
        std::vector<Bytes> expected;
        if (guard == 0) {
            using namespace view::command_feedback;
            for (auto text : {"say hi"}) {
                auto denial = diagnostic(text, {translated("command.unknown.command"), 0}, true);
                expected.push_back(m.h.wire.system_chat(denial.message));
                expected.push_back(m.h.wire.system_chat(denial.context.value()));
            }
        }
        require(m.poll(0) == expected, "only the disabled operator roots return diagnostics to the sender");
        for (unsigned i = 1; i < m.peers.size(); ++i) require(m.poll(i).empty(), "no privilege escalation");
    }
}

CIRCUIT_TEST("teammsg and tm follow restored membership and each teammate's chat registry") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        WorldDump initial{};
        initial.next_entity_id = 1;
        initial.entity_namespace = ns;
        Scoreboard::Image scores;
        auto& team = scores.teams["amber"];
        team.display.text = "Amber";
        team.members = {"alice", "bob", "offline"};
        initial.scores = ScoreSnapshot(std::move(scores));
        Messages m(version, {.limited = true, .state = &initial, .extra = {.teams = true}});
        m.h.command("teammsg hello");
        m.h.network.receive(m.peers[1], m.h.play("chat_command").string("tm hello").take());
        m.pump();
        const auto full = m.poll(0), minimal = m.poll(1);
        require(full.size() == 2 && minimal.size() == 2 && m.poll(2).empty(), "online team members only");
        for (unsigned i : {0u, 1u}) {
            protocol::Reader chat(full[i]), system(minimal[i]);
            require(chat.varint() == m.h.packet("disguised_chat") &&
                    protocol::nbt::read_network(chat).value().text() == "hello" && chat.varint() == (i ? 6 : 7),
                    "team holders in the recorded registry order");
            const auto sender = protocol::nbt::read_network(chat).value();
            require(sender.find("insertion") && sender.find("insertion")->text() == Messages::names[i] &&
                    chat.boolean() == true, "decorated sender and team target");
            const auto target = protocol::nbt::read_network(chat).value();
            require(!chat.remaining() && system.varint() == m.h.packet("system_chat"), "one translated fallback");
            const auto line = protocol::nbt::read_network(system).value();
            const auto* args = line.find("with");
            require(line.find("translate") && line.find("translate")->text() == (i ? "chat.type.team.sent" : "chat.type.team.text") &&
                    args && args->items().size() == 3 && args->items()[0] == target && args->items()[1] == sender,
                    "both clients see the same team and sender");
        }
    }
}

CIRCUIT_TEST("turning off command feedback keeps both sides of a minimal registry whisper") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        WorldDump initial{};
        initial.next_entity_id = 1;
        initial.entity_namespace = ns;
        initial.game_rules["sendCommandFeedback"] = 0;
        Messages m(version, {.limited = true, .state = &initial, .extra = {.operations = true}});
        for (auto command : {"gamerule sendCommandFeedback", "tell bob hello"})
            m.h.network.receive(m.peers[1], m.h.play("chat_command").string(command).take());
        m.pump();
        const auto lines = m.poll(1);
        require(lines.size() == 2 && m.poll(0).empty() && m.poll(2).empty(), "silent query and two private messages");
        std::size_t i{};
        for (auto key : {"commands.message.display.outgoing", "commands.message.display.incoming"}) {
            protocol::Reader in(lines[i++]);
            require(in.varint() == m.h.packet("system_chat"), "minimal registry whisper");
            const auto text = protocol::nbt::read_network(in).value();
            require(text.find("translate") && text.find("translate")->text() == key, "echo before delivery");
        }
    }
}

CIRCUIT_TEST("message fallback follows the recipient registry and a rejected expansion cannot send a prefix") {
    for (auto version : {"java-1.21.4", "java-1.21.8"}) {
        Messages m(version, true, true, true);
        const auto standard = m.h.packet("disguised_chat");
        const auto minimal = m.h.packet("system_chat");
        m.h.command("say hello");
        m.h.command("tell bob direct");
        m.pump();
        for (unsigned i = 0; i < m.peers.size(); ++i) {
            const auto events = m.poll(i);
            require(events.size() == (i == 2 ? 1 : 2), "one broadcast, one private exchange");
            for (const auto& packet : events) {
                protocol::Reader body(packet);
                require(body.varint() == (i == 1 ? minimal : standard), "respect negotiation");
                if (i == 1) {
                    const auto component = protocol::nbt::read_network(body).value();
                    const auto* key = component.find("translate");
                    require(key && (key->text() == "chat.type.announcement" ||
                                    key->text() == "commands.message.display.incoming") &&
                            body.boolean() == false && !body.remaining(), "translated minimal component");
                }
            }
        }
        m.h.command("msg @a first @a and @a[bad=field]");
        m.h.command("me invalid @a[");
        m.pump();
        require(m.poll(0).size() == 4 && m.poll(1).empty() && m.poll(2).empty(), "validation precedes delivery");
        // A character that no client sends ends the connection (join/inputs).
        m.h.command("say illegal\ntext");
        m.sessions.process(m.h.network, m.h.out, *m.h.engine);
        m.h.out.flush();
        require(m.h.network.delivered(m.peers[0]).kicked == "translate:multiplayer.disconnect.illegal_characters" && !m.sessions.find(m.peers[0]),
                "an illegal character closes the connection");
    }
}

} // namespace
} // namespace circuit::test::avatar
