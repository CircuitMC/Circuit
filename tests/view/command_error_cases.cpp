// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/command_feedback.hpp"
#include "../../src/view/title.hpp"
#include "avatar_fixture.hpp"
#include "../../src/server/refusal.hpp"

namespace circuit::test::avatar {
namespace {
using namespace view::command_feedback;

const Tag& detail(const Tag& line) {
    const auto* parts = line.find("extra");
    require(line.keys() == std::vector<std::string>{"color", "extra", "text"} &&
            line.find("color")->text() == "red" && line.find("text")->text().empty() &&
            parts && parts->items().size() == 1, "observed red wrapper");
    return parts->items().front();
}

CIRCUIT_TEST("command errors distinguish no cursor, start, multibyte prefixes and end of input") {
    for (bool modern : {false, true}) {
        const auto reason = translated("command.unknown.command");
        require(!diagnostic("title", {reason}, modern).context, "an execution error has no syntax line");
        const auto at_zero = diagnostic("title", {reason, 0}, modern);
        const auto& first = detail(at_zero.context.value()).find("extra")->items();
        require(first.size() == 2 && first.front().find("text")->text() == "title" &&
                first.front().find("underlined")->integer() == 1 && first.back().find("italic")->integer() == 1,
                "cursor zero omits the empty prefix");
        const std::string input = "ab中文12345678!";
        const auto middle = diagnostic(input, {reason, input.size() - 1}, modern);
        const auto& context_line = detail(middle.context.value());
        const auto& parts = context_line.find("extra")->items();
        const auto* click = context_line.find(modern ? "click_event" : "clickEvent");
        require(parts.size() == 4 && parts[0].find("")->text() == "..." &&
                parts[1].find("")->text() == "中文12345678" && parts[2].find("text")->text() == "!" &&
                click && click->find(modern ? "command" : "value")->text() == "/" + input,
                "preserve complete characters and the exact suggestion");
        const auto end = diagnostic("title", {reason, 5}, modern);
        const auto& last = detail(end.context.value()).find("extra")->items();
        require(last.size() == 2 && last.front().find("")->text() == "title" &&
                last.back().find("translate")->text() == "command.context.here", "no red tail at end of input");
    }
}

CIRCUIT_TEST("duration errors retain the first failing byte position, typed arguments and separator") {
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        const auto error = [&](std::string_view cmd, std::string_view key, std::size_t cursor) {
            const auto result = view::title_update(wire, cmd, 10);
            require(!result && result.error().cursor == cursor &&
                    result.error().reason.find("translate")->text() == key, cmd);
            return result.error();
        };
        const auto low = error("times -1 4 5", "argument.time.tick_count_too_low", 18);
        const auto* numbers = low.reason.find("with");
        require(numbers && (version == 769 ? numbers->type() == TagType::int_array :
                numbers->type() == TagType::list && numbers->element() == TagType::int_), "typed minimum and ticks");
        const auto bad = error("times 1 2.3.4 3", "parsing.float.invalid", 18);
        require(bad.reason.find("with")->items().at(0).text() == "2.3.4", "malformed number preserved");
        error("times 1 4s! 3", "command.expected.separator", 20);
        error("times 1 4S 3", "argument.time.invalid_unit", 20);
        error("times 1  2 3", "parsing.float.expected", 18);
        error("times 1 2", "command.unknown.command", 19);
        error("times 1 2 3 4", "command.unknown.argument", 22);
        error("clear 1", "command.unknown.argument", 16);
        error("title", "command.unknown.command", 15);
        error("foo text", "command.unknown.argument", 10);
    }
}

CIRCUIT_TEST("component diagnostics use the original channel offset and the protocol's literal grammar") {
    for (int version : {769, 772}) {
        const server::Wire wire(version, {});
        const bool modern = version == 772;
        const auto inspect = [&](std::string_view argument, std::string_view key, std::size_t at) {
            const auto result = view::title_update(wire, "subtitle " + std::string(argument), 14);
            require(!result && result.error().cursor == 23 + at &&
                    result.error().reason.find("translate")->text() == key, argument);
            return result.error().reason;
        };
        const std::string color = R"({"text":"Alert","color":"not_a_color"})";
        const auto invalid = inspect(color, "argument.component.invalid", modern ? 0 : color.size());
        require(invalid.find("with")->items().front().text() == "Invalid color name: not_a_color",
                "bad color is an argument to the translated error");
        const auto number = inspect("734", "argument.component.invalid", modern ? 0 : 3);
        require(number.find("with")->items().front().text().contains("734"), "the failed input is rendered");
        const std::string token = R"("a \"word\"")";
        inspect(token + " rest", "command.unknown.argument", token.size() + 1);
        inspect(R"({"text":"a b"})" " more", "command.unknown.argument", 15);
        if (modern) {
            inspect("hello:next", "command.expected.separator", 5);
            inspect("simple words", "command.unknown.argument", 7);
            inspect("'not closed", "snbt.parser.invalid_string_contents", 11);
            const auto literal = inspect("{label   \"broken\"}", "argument.literal.incorrect", 9);
            require(literal.find("with")->items().front().text() == ":", "missing object separator");
        } else {
            const auto bare = inspect("NotJson", "argument.component.invalid", 0);
            require(bare.find("with")->items().front().text().contains("column 1 path $"), "root JSON location");
            const auto key = inspect("{  label:0}", "argument.component.invalid", 4);
            require(key.find("with")->items().front().text().contains("column 5 path $."), "object JSON location");
            const auto quote = inspect("\"unfinished", "argument.component.invalid", 11);
            require(quote.find("with")->items().front().text().contains("Unterminated string"), "quoted JSON location");
        }
    }
}

CIRCUIT_TEST("only the issuer sees title failures and the next command in the same inbox still works") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules, nullptr, 0, true);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{8, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        h.selected({});
        std::size_t seen{};
        h.selected(peer->id(), seen, {});
        const auto before = h.queue.next_admission();
        h.command("title Bob times -1 4 5");
        h.command("title Bob reset 1");
        h.command("title Missing clear");
        h.command("title Bob reset");
        h.sessions.process(h.network, h.out, *h.engine);
        h.out.flush();
        const int chat = h.packet("system_chat");
        const std::vector<int> channels{chat, h.packet("set_title_text"), h.packet("set_subtitle_text"),
                          h.packet("set_action_bar_text"), h.packet("set_titles_animation"), h.packet("clear_titles")};
        const auto actor = h.selected(channels);
        require(actor.size() == 6 && h.selected(peer->id(), seen, channels) == std::vector<Bytes>{h.wire.clear_titles(true)},
                "two syntax pairs, one execution failure and one private success");
        std::size_t n{};
        for (auto key : {"argument.time.tick_count_too_low", "command.unknown.argument", "argument.entity.notfound.player"}) {
            protocol::Reader in(actor.at(n++));
            require(in.varint() == chat, "private diagnostic type");
            const auto line = protocol::nbt::read_network(in).value();
            require(detail(line).find("translate")->text() == key && in.boolean() == false && in.remaining() == 0,
                    "reason precedes suggestion");
            if (n == 5) break;
            protocol::Reader after(actor.at(n++));
            require(after.varint() == chat, "syntax line type");
            const auto hint = protocol::nbt::read_network(after).value();
            require(detail(hint).find("extra")->items().back().find("translate")->text() == "command.context.here" &&
                    after.boolean() == false && after.remaining() == 0, "syntax has context");
        }
        require(!h.queue.size() && h.queue.next_admission() == before, "an invalid command consumes no admissions");
    }
}
CIRCUIT_TEST("disabled title roots fail before looking up players, syntax or command dispatch") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules);
        h.join();
        auto peer = h.network.connect(h.bundle.protocol);
        h.network.admit({peer, {protocol::Uuid{8, 9}.text(), "Bob", false, {}}, "en_us", 2, 127, 1});
        h.network.receive(peer->id(), h.play("accept_teleportation").varint(1).take());
        h.tick();
        const auto chat = h.packet("system_chat");
        const auto commands = h.packet("commands");
        require(h.selected({commands}) == std::vector<Bytes>{h.wire.empty_commands()}, "local command declaration stays disabled");
        std::size_t seen{};
        h.selected(peer->id(), seen, {});
        const auto before = h.queue.next_admission();
        constexpr std::string_view examples[]{
            R"(title Bob title "not an operator")", "title Nobody times -2 5 3", "title", "title Bob title {"
        };
        for (auto text : examples) h.command(text);
        h.command("titleExtra Bob clear");
        h.command("gamerule keepInventory true");
        h.command("TITLE Bob clear");
        h.command("title Bob title \n");
        h.command("title Bob title " + std::string(1024, 'x'));
        std::vector<std::string> dispatched;
        h.sessions.process(h.network, h.out, *h.engine, [&](auto, const auto&, const auto& intent) {
            if (const auto* cmd = std::get_if<server::intent::Command>(&intent)) dispatched.push_back(cmd->text);
        });
        h.out.flush();
        require(dispatched == std::vector<std::string>{"titleExtra Bob clear", "gamerule keepInventory true", "TITLE Bob clear"},
                "only the exact supported root is intercepted");
        const std::vector<int> channels{chat, commands, h.packet("player_chat"), h.packet("block_changed_ack"),
                                      h.packet("set_title_text"), h.packet("set_subtitle_text"),
                                      h.packet("set_action_bar_text"), h.packet("clear_titles"), h.packet("set_titles_animation")};
        require(h.selected(peer->id(), seen, channels).empty(), "an observer sees no packets");
        const auto frames = h.selected(channels);
        require(frames.size() == 2 * std::size(examples), "exactly two messages per command");
        std::size_t i{};
        for (auto text : examples) {
            const auto reply = diagnostic(text, {translated("command.unknown.command"), 0}, h.bundle.protocol == 772);
            require(frames[i] == h.wire.system_chat(reply.message) &&
                    frames[i + 1] == h.wire.system_chat(reply.context.value()), "hide argument validity and player presence");
            i += 2;
        }
        require(!h.queue.size() && h.queue.next_admission() == before, "no player or simulation side effect");
    }
}

CIRCUIT_TEST("disabled title diagnostics respect chat visibility and complete signed command validation") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Host h(game, player_rules);
        h.join();
        h.tick();
        h.selected({});
        const auto options = [&](int mode) {
            h.input(h.play("client_information").string("en_us").i8(2).varint(mode).boolean(false)
                         .u8(127).varint(1).boolean(true).boolean(false).varint(0).take());
        };
        constexpr std::string_view cmd = "title @s reset";
        auto signed_packet = h.play("chat_command_signed");
        signed_packet.string(cmd).i64(12).i64(98).varint(0).varint(0).u8(0).u8(0).u8(0);
        if (h.bundle.protocol == 772) signed_packet.u8(0);
        auto frame = signed_packet.take();
        options(2);
        h.command(cmd);
        options(1);
        h.input(frame);
        h.tick();
        const auto selected = h.selected({h.packet("system_chat"), h.packet("clear_titles"), h.packet("player_chat")});
        auto disabled = Tag::compound();
        disabled.set("color", Tag::string("red"));
        disabled.set("translate", Tag::string("chat.disabled.options"));
        const auto error = diagnostic(cmd, {translated("command.unknown.command"), 0}, h.bundle.protocol == 772);
        require(selected == std::vector<Bytes>{h.wire.system_chat(disabled), h.wire.system_chat(error.message),
                    h.wire.system_chat(error.context.value())}, "hidden notice wins, system-only accepts errors");
        frame.pop_back();
        h.input(std::move(frame));
        h.tick();
        require(!h.sessions.find(h.id) && h.network.delivered(h.id).kicked ==
                    server::refusal::generic(server::refusal::undecodable("chat_command_signed")) &&
                h.selected({h.packet("system_chat")}).empty(), "truncated acknowledgements fail before command handling");
    }
}

} // namespace
} // namespace circuit::test::avatar
