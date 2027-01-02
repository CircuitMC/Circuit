// SPDX-License-Identifier: AGPL-3.0-only
#include "title.hpp"
#include "calendar_feedback.hpp"
#include "operation_feedback.hpp"
#include "../server/snbt.hpp"
#include "../server/text_component.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <vector>

namespace circuit::view {
namespace {
using auth::Json;
using protocol::nbt::Tag;
using protocol::nbt::TagType;

// Protocol 772 takes SNBT. Normalize the literal subset to JSON, keeping
// whitespace inside quotes and leaving string escape validation to Json.
// A command block holds 32,500 characters, a line of a function more.
constexpr std::size_t max_component = std::size_t{1} << 16;

bool after_colon(std::string_view json) { // before its last character
    json.remove_suffix(1);
    const auto last = json.find_last_not_of(" \t\r\n");
    return last != json.npos && json[last] == ':';
}

std::optional<std::string> literal_json(std::string_view text) {
    std::string result;
    char quote{};
    // The open brackets: whether each is the list of a translation's arguments.
    std::vector<bool> open;
    std::string word; // the last name or text
    while (!text.empty()) {
        const auto rest = text;
        const char c = text.front();
        text.remove_prefix(1);
        if (quote) {
            if (c == quote) {
                result += '"';
                quote = 0;
            } else if (c == '\\') {
                if (text.empty()) return {};
                if (text.front() != '\'') result += '\\';
                result += text.front();
                text.remove_prefix(1);
            } else {
                if (c == '"') result += '\\';
                result += c;
                word += c;
            }
        } else if (c == '"' || c == '\'') {
            quote = c;
            result += '"';
            word.clear();
        } else if (std::string_view(" \t\r\n[]{}:,").contains(c)) {
            result += c;
            if (c == '[' || c == '{') {
                open.push_back(c == '[' && word == "with" && !open.empty() && result.size() > 1 && after_colon(result));
                // [I;1,2] and its like are lists here.
                if (open.back() && text.size() > 1 && std::string_view("BIL").contains(text.front()) && text[1] == ';') text.remove_prefix(2);
            } else if ((c == ']' || c == '}') && !open.empty()) open.pop_back();
        } else {
            const auto token = rest.substr(0, rest.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.+-"));
            if (token.empty()) return {};
            const bool argument = !open.empty() && open.back() && std::string_view("+-.0123456789").contains(c);
            if (argument && (std::string_view("bBsSlLfFdD").contains(token.back()) || token.find_first_of(".eE") != token.npos))
                result.append("{\"\\u0001\":\"").append(token).append("\"}");
            else if (token == "1b" || token == "0b") result += token == "1b" ? "true" : "false";
            else if (token == "true" || token == "false" || std::string_view("+-.0123456789").contains(c)) {
                // The suffix of a number only tells its type.
                const bool typed = token.size() > 1 && std::string_view("bBsSlLfFdD").contains(token.back()) &&
                                   std::string_view(".0123456789").contains(token[token.size() - 2]);
                result += token.substr(0, token.size() - typed);
            }
            else {
                result += '"';
                result += token;
                result += '"';
                word = token;
            }
            text = rest.substr(token.size());
        }
    }
    if (quote) return {};
    return result;
}

std::optional<std::string> color_name(std::string color) {
    constexpr std::string_view names[]{"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple",
                                       "gold", "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple",
                                       "yellow", "white"};
    if (std::ranges::contains(names, color)) return color;
    if (color.size() != 7 || color[0] != '#') return {};
    for (std::size_t i = 1; i < color.size(); ++i) {
        char& c = color[i];
        if (c >= 'a' && c <= 'f') c -= 'a' - 'A';
        if (!(c >= '0' && c <= '9') && !(c >= 'A' && c <= 'F')) return {};
    }
    return color;
}

std::optional<Tag> literal(const Json& value) {
    if (value.kind() == Json::Kind::string) return Tag::string(value.as_string());
    const bool list = value.kind() == Json::Kind::array;
    if (list && value.items().empty()) return {};
    const auto& first = list ? value.items().front() : value;
    const auto* text = first.kind() == Json::Kind::string ? &first.as_string() : first.string("text");
    if (!text) return {};
    // Only literal text and display styles can reach the client. Never pass
    // arbitrary NBT, executable events or dynamic content through this path.
    for (const auto& [key, field] : first.members()) {
        if (first.find(key) != &field) return {};
        if (key == "bold" || key == "italic" || key == "underlined" || key == "strikethrough" || key == "obfuscated") {
            if (field.kind() != Json::Kind::boolean) return {};
        } else if (key == "color") {
            if (field.kind() != Json::Kind::string) return {};
        } else if (key == "extra") {
            if (list || field.kind() != Json::Kind::array || field.items().empty()) return {};
        } else if (key == "type") {
            if (field.kind() != Json::Kind::string || field.as_string() != "text") return {};
        } else if (key != "text" && (field.kind() == Json::Kind::object || field.kind() == Json::Kind::array)) {
            return {};
        }
    }
    auto result = Tag::compound();
    if (const auto* color = first.string("color")) {
        auto name = color_name(*color);
        if (!name) return {};
        result.set("color", Tag::string(std::move(*name)));
    }
    const auto style = [&](const char* name) {
        if (const auto* field = first.find(name)) result.set(name, Tag::boolean(field->as_bool()));
    };
    style("underlined");
    const auto* extra = list ? &value : first.find("extra");
    if (extra && (!list || extra->items().size() > 1)) {
        auto children = Tag::list(TagType::end);
        for (std::size_t i = list ? 1 : 0; i < extra->items().size(); ++i) {
            auto child = literal(extra->items()[i]);
            if (!child || (children.element() != TagType::end && children.element() != child->type())) return {};
            children.push(std::move(*child));
        }
        result.set("extra", std::move(children));
    }
    result.set("text", Tag::string(*text));
    style("bold");
    style("italic");
    style("strikethrough");
    style("obfuscated");
    if (result.items().size() == 1) return Tag::string(*text);
    return result;
}

using command_feedback::CommandError;

CommandError component_failure(std::size_t cursor, std::string message) {
    using namespace command_feedback;
    return {translated("argument.component.invalid", strings({message})), cursor};
}

// The JSON reader in 769 reports the problem inside the argument. Its
// line and column are scoped to the component, not the entire command.
CommandError json_failure(std::string_view input, std::size_t offset, std::size_t position,
                          std::string_view path, bool unterminated = false) {
    const auto before = input.substr(0, position);
    const auto line = 1 + std::ranges::count(before, '\n');
    const auto start = before.rfind('\n');
    std::size_t column = 1;
    for (const unsigned char c : before.substr(start == before.npos ? 0 : start + 1))
        if (!command_feedback::continuation(c)) column += c >= 0xf0 ? 2 : 1;
    // The reader gives up at the end before it looks for an unknown form.
    if (!unterminated && position == input.size())
        return component_failure(offset + position, std::format("End of input at line {} column {} path {}", line, column, path));
    const auto reason = unterminated ? "Unterminated string" :
        "Use JsonReader.setStrictness(Strictness.LENIENT) to accept malformed JSON";
    return component_failure(offset + position, std::format(
        "{} at line {} column {} path {}\nSee https://github.com/google/gson/blob/main/Troubleshooting.md#malformed-json",
        reason, line, column, path));
}

// Locate the end of one argument before normalizing SNBT. Bytes consumed
// by escapes and quote conversion must not move the cursor in the input.
std::expected<std::size_t, CommandError> component_end(std::string_view text, std::size_t offset, bool modern) {
    using namespace command_feedback;
    constexpr std::string_view word = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.+-";
    constexpr std::string_view space = " \r\n\t";
    std::array<char, 16> stack{};
    std::size_t depth{}, pos{};
    bool key{};
    const auto bad = [&](std::size_t at) {
        return std::unexpected(CommandError{translated("argument.component.invalid"), offset + at});
    };
    while (pos < text.size()) {
        const auto begin = pos;
        const char c = text[pos++];
        if (space.contains(c)) continue;
        if (c == '{' || c == '[') {
            if (depth == stack.size()) return bad(begin);
            stack[depth++] = c;
            key = c == '{';
            if (!modern && depth == 1 && key && pos == text.size()) return std::unexpected(json_failure(text, offset, pos, "$."));
            continue;
        }
        if (c == '}' || c == ']') {
            if (!depth || stack[depth - 1] != (c == '}' ? '{' : '[')) return bad(begin);
            if (--depth == 0) return pos;
            key = false;
            continue;
        }
        if (depth && (c == ',' || c == ':')) {
            key = c == ',' && stack[depth - 1] == '{';
            continue;
        }
        if (c == '"' || c == '\'') {
            if (c == '\'' && !modern) return std::unexpected(json_failure(text, offset, pos, key ? "$." : "$"));
            bool closed{};
            while (pos < text.size()) {
                const char ch = text[pos++];
                if (ch == c) { closed = true; break; }
                if (ch == '\\' && pos < text.size()) ++pos;
            }
            if (!closed) {
                if (!modern) return std::unexpected(json_failure(text, offset, pos, "$", true));
                return std::unexpected(CommandError{translated("snbt.parser.invalid_string_contents"), offset + pos});
            }
        } else if (word.contains(c)) {
            while (pos < text.size() && word.contains(text[pos])) ++pos;
            const auto token = text.substr(begin, pos - begin);
            if (!modern) {
                if (key) return std::unexpected(json_failure(text, offset, begin + 1, "$."));
                if (token != "true" && token != "false" && token != "null" && !std::string_view("-0123456789").contains(c))
                    return std::unexpected(json_failure(text, offset, begin, "$"));
            }
        } else {
            if (!modern && !depth) return std::unexpected(json_failure(text, offset, begin, "$"));
            return bad(begin);
        }
        if (!depth) return pos;
        if (key) {
            key = false;
            while (pos < text.size() && space.contains(text[pos])) ++pos;
            if (modern && (pos == text.size() || text[pos] != ':'))
                return std::unexpected(CommandError{translated("argument.literal.incorrect", strings({":"})), offset + pos});
        }
    }
    return bad(pos);
}

CommandError invalid_literal(const Json& value, std::string_view input, std::size_t start, bool modern) {
    const auto cursor = modern ? start : start + input.size();
    if (value.kind() == Json::Kind::array && value.items().empty())
        return component_failure(cursor, modern ?
            "Failed to parse either. First: Failed to parse either. First: Not a string; Second: List must have contents; Second: Not a map: []" :
            "Failed to parse either. First: Failed to parse either. First: Not a string: []; Second: List must have contents; Second: Not a JSON object: []");
    if (auto reason = server::text::refusal(value, *protocol::ContentTables::for_protocol(modern ? 772 : 769)))
        return component_failure(cursor, std::move(*reason));
    return {command_feedback::translated("argument.component.invalid"), cursor};
}

// Where a whole number ends that does not fit an int: the SNBT of 1.21.8
// then expects a fraction.
std::optional<std::size_t> overflow(std::string_view text) {
    char quote{};
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        else if ((c >= '0' && c <= '9') || c == '-' || c == '+') {
            const auto end = std::min(text.find_first_of(",:]} \t\r\n", i), text.size());
            auto token = text.substr(i, end - i);
            if (token.front() == '+') token.remove_prefix(1);
            std::int32_t value{};
            const auto [last, error] = std::from_chars(token.data(), token.data() + token.size(), value);
            if (error == std::errc::result_out_of_range && last == token.data() + token.size() &&
                (end == text.size() || text[end] != ':')) return end;
            i = end - 1;
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
            i = std::min(text.find_first_of(",:]} \t\r\n", i), text.size()) - 1;
        }
    }
    return {};
}
} // namespace

std::expected<Tag, command_feedback::CommandError> written_component(std::string_view args, std::size_t cursor, bool modern) {
    const ResolveText same = [](const Tag& text) -> std::expected<Tag, command_feedback::CommandError> { return text; };
    return command_component(args, cursor, modern, &same);
}

std::expected<std::size_t, command_feedback::CommandError>
component_length(std::string_view text, std::size_t offset, bool modern) {
    if (modern) {
        auto value = server::snbt::read(text, 0, true);
        if (value) {
            // A bare word gives back the blanks behind it.
            while (value->end > 1 && text[value->end - 1] == ' ') --value->end;
            return value->end;
        }
        auto& reason = value.error();
        if (reason.cursor) *reason.cursor += offset;
        return std::unexpected(command_feedback::command_failure(reason, true));
    }
    return component_end(text, offset, false);
}

std::expected<protocol::Bytes, command_feedback::CommandError>
title_update(const server::Wire& wire, std::string_view payload, std::size_t offset, const ResolveText* resolve) {
    using namespace command_feedback;
    const auto syntax = [](std::string key, std::size_t cursor) {
        return std::unexpected(CommandError{translated(std::move(key)), cursor});
    };
    if (payload.size() > max_component || offset > max_component - payload.size()) return syntax("command.unknown.argument", 0);
    const auto split = payload.find(' ');
    const auto verb = payload.substr(0, split);
    const auto end = offset + payload.size();
    auto cursor = offset + verb.size();
    auto args = payload.substr(verb.size());
    const auto extra = [&] {
        return syntax("command.unknown.argument", cursor + (args.size() > 1));
    };
    if (verb == "clear" || verb == "reset") {
        if (!args.empty()) return extra();
        return wire.clear_titles(verb == "reset");
    }
    if (verb == "times") {
        std::array<int, 3> ticks{};
        for (int& tick : ticks) {
            if (args.empty()) return syntax("command.unknown.command", cursor);
            if (args.size() == 1) return extra();
            ++cursor;
            args.remove_prefix(1);
            const auto field = args.substr(0, args.find(' '));
            const auto value = server::parse_duration(field, 0, cursor);
            if (!value)
                return std::unexpected(CommandError{calendar_error(value.error(), wire.protocol() == 772), value.error().cursor});
            tick = *value;
            cursor += field.size();
            args.remove_prefix(field.size());
        }
        if (!args.empty()) return extra();
        return wire.title_times(ticks[0], ticks[1], ticks[2]);
    }
    using Part = server::Wire::TitlePart;
    Part part;
    if (verb == "title") part = Part::title;
    else if (verb == "subtitle") part = Part::subtitle;
    else if (verb == "actionbar") part = Part::actionbar;
    else return syntax("command.unknown.argument", offset);
    if (args.empty()) return syntax("command.unknown.command", end);
    if (args.size() == 1) return extra();
    args.remove_prefix(1);
    ++cursor;
    auto component = command_component(args, cursor, wire.protocol() == 772, resolve);
    if (!component) return std::unexpected(component.error());
    return wire.title_text(part, *component);
}

std::expected<protocol::nbt::Tag, command_feedback::CommandError>
command_component(std::string_view args, std::size_t cursor, bool modern, const ResolveText* resolve) {
    using namespace command_feedback;
    const auto syntax = [](std::string key, std::size_t at) {
        return std::unexpected(CommandError{translated(std::move(key)), at});
    };
    if (args.size() > max_component || cursor > max_component - args.size()) return syntax("command.unknown.argument", 0);
    if (args.empty()) return syntax("command.unknown.command", cursor);
    std::optional<std::string> normalized;
    if (modern) normalized = literal_json(args);
    if (!modern || normalized) {
        const auto parsed = Json::parse(modern ? std::string_view(*normalized) : args, 16);
        if (parsed) {
            if (const auto end = modern ? overflow(args) : std::nullopt)
                return std::unexpected(CommandError{translated("argument.literal.incorrect", strings({"."})), cursor + *end});
            auto component = literal(*parsed);
            // The plain form keeps the member order of its recordings.
            // Everything it leaves out needs the complete reader.
            server::text::Fault fault;
            if (const auto* tables = protocol::ContentTables::for_protocol(modern ? 772 : 769)) {
                if (auto whole = server::text::read(*parsed, *tables, &fault)) {
                    if (server::text::dynamic(*whole)) {
                        if (!resolve) return syntax("argument.component.invalid", cursor);
                        return (*resolve)(*whole);
                    }
                    // A fault of a style counts where the plain form skips the field.
                    if (!component || protocol::nbt::canonical(*component) != protocol::nbt::canonical(*whole))
                        component = std::move(whole);
                } else if (!fault.style.empty()) component.reset();
            }
            if (!component) return std::unexpected(invalid_literal(*parsed, args, cursor, modern));
            return std::move(*component);
        }
    }
    // Only malformed input needs a second scan. Reconstruct the failure
    // position in the original command, before any SNBT-to-JSON conversion.
    const auto consumed = component_end(args, cursor, modern);
    if (!consumed) return std::unexpected(consumed.error());
    if (*consumed < args.size()) {
        cursor += *consumed;
        args.remove_prefix(*consumed);
        if (args.front() != ' ') return syntax("command.expected.separator", cursor);
        return syntax("command.unknown.argument", cursor + (args.size() > 1));
    }
    return syntax("argument.component.invalid", cursor);
}

std::optional<command_feedback::CommandError>
message_fault(const server::Wire& wire, std::string_view command, std::size_t start) {
    const auto word = [&](std::size_t at) { // the start of the next argument
        at = command.find(' ', at);
        return at == command.npos ? command.size() : at + 1;
    };
    const ResolveText shown = [](const Tag&) { return Tag::string(""); };
    const auto root = command.substr(start, command.find(' ', start) - start);
    auto at = word(start);
    if (root == "title") {
        at = word(at);
        if (const auto packet = title_update(wire, command.substr(at), at, &shown); !packet) return packet.error();
        return {};
    }
    if (root == "tellraw") at = word(at);
    else if (root == "bossbar") {
        const auto verb = command.substr(at, command.find(' ', at) - at);
        at = word(word(at));
        if (verb == "set" && command.substr(at).starts_with("name ")) at = word(at);
        else if (verb != "add") return {};
    } else return {};
    if (const auto text = command_component(command.substr(at), at, wire.protocol() == 772, &shown); !text) return text.error();
    return {};
}
} // namespace circuit::view
