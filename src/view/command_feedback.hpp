// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>
#include <initializer_list>
#include <utility>

namespace circuit::view::command_feedback {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

inline Tag translated(std::string key, Tag arguments = {}) {
    auto tag = Tag::compound();
    tag.set("translate", Tag::string(std::move(key)));
    if (!arguments.items().empty()) tag.set("with", std::move(arguments));
    return tag;
}

inline Tag numeric_arguments(std::string key, std::initializer_list<int> args, bool modern) {
    // 769 uses an int array, 772 a list of integer tags.
    auto result = Tag::compound();
    if (!modern) result.set("with", Tag::int_array(args));
    else {
        auto list = Tag::list(TagType::int_);
        for (int n : args) list.push(Tag::int_(n));
        result.set("with", std::move(list));
    }
    result.set("translate", Tag::string(std::move(key)));
    return result;
}

inline Tag strings(std::initializer_list<std::string_view> values) {
    auto args = Tag::list(TagType::string);
    for (auto value : values) args.push(Tag::string(std::string(value)));
    return args;
}

inline Tag red_line(Tag part) {
    auto line = protocol::nbt::colored_text("", "red");
    auto parts = Tag::list(TagType::compound);
    parts.push(std::move(part));
    line.set("extra", std::move(parts));
    return line;
}

inline bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xc0) == 0x80; }

inline std::size_t context_start(std::string_view input, std::size_t cursor) {
    // Keep the exact input for the suggestion. A cursor is a byte offset,
    // but the visible prefix is limited to ten characters.
    auto start = cursor;
    for (int count = 0; start && count < 10; ++count) {
        do { --start; } while (start && continuation(input[start]));
    }
    return start;
}

inline Tag context(std::string_view input, std::size_t cursor, bool modern, std::string_view plain_key = "text") {
    const auto start = context_start(input, cursor);
    const auto plain = [plain_key](std::string_view value) {
        auto tag = Tag::compound();
        tag.set(std::string(plain_key), Tag::string(std::string(value)));
        return tag;
    };
    auto parts = Tag::list(TagType::compound);
    if (start) parts.push(plain("..."));
    parts.push(plain(input.substr(start, cursor - start)));
    if (cursor < input.size()) {
        auto rest = protocol::nbt::colored_text(std::string(input.substr(cursor)), "red");
        rest.set("underlined", Tag::boolean(true));
        parts.push(std::move(rest));
    }
    auto here = translated("command.context.here");
    here.set("color", Tag::string("red"));
    here.set("italic", Tag::boolean(true));
    parts.push(std::move(here));
    auto line = protocol::nbt::colored_text("", "gray");
    line.set("extra", std::move(parts));
    auto click = Tag::compound();
    click.set("action", Tag::string("suggest_command"));
    click.set(modern ? "command" : "value", Tag::string("/" + std::string(input)));
    line.set(modern ? "click_event" : "clickEvent", std::move(click));
    return red_line(std::move(line));
}

} // namespace circuit::view::command_feedback
