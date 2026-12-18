// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/view/command_feedback.hpp"
#include "../../src/view/command_error.hpp"
#include "../../src/view/title.hpp"
#include "../support/check.hpp"

namespace circuit::test {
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
} // namespace
} // namespace circuit::test
