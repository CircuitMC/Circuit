// SPDX-License-Identifier: AGPL-3.0-only
#include "command_error.hpp"
#include "command_feedback.hpp"
#include <algorithm>

namespace circuit::view::command_feedback {
namespace {
// Keep the observed compound order without changing existing command
// packets. The reason and the cursor are separate non-overlay messages.
Tag wrapped(Tag part) {
    auto children = Tag::list(TagType::compound);
    children.push(std::move(part));
    auto result = Tag::compound();
    result.set("color", Tag::string("red"));
    result.set("extra", std::move(children));
    result.set("text", Tag::string(""));
    return result;
}

Tag suggestion(std::string_view input, std::size_t cursor, bool modern) {
    auto parts = Tag::list(TagType::compound);
    if (cursor) {
        const auto start = context_start(input, cursor);
        const auto plain = [&](std::string_view text) {
            auto tag = Tag::compound();
            tag.set("", Tag::string(std::string(text)));
            parts.push(std::move(tag));
        };
        if (start) plain("...");
        plain(input.substr(start, cursor - start));
    }
    if (cursor < input.size()) {
        auto tail = Tag::compound();
        tail.set("color", Tag::string("red"));
        tail.set("underlined", Tag::boolean(true));
        tail.set("text", Tag::string(std::string(input.substr(cursor))));
        parts.push(std::move(tail));
    }
    auto here = Tag::compound();
    here.set("color", Tag::string("red"));
    here.set("italic", Tag::boolean(true));
    here.set("translate", Tag::string("command.context.here"));
    parts.push(std::move(here));
    auto click = Tag::compound();
    click.set("action", Tag::string("suggest_command"));
    click.set(modern ? "command" : "value", Tag::string("/" + std::string(input)));
    auto line = Tag::compound();
    line.set(modern ? "click_event" : "clickEvent", std::move(click));
    line.set("color", Tag::string("gray"));
    line.set("extra", std::move(parts));
    line.set("text", Tag::string(""));
    return wrapped(std::move(line));
}
} // namespace

bool illegal_chat_text(std::string_view text) {
    // The wire reader already checked UTF-8 and the UTF-16 length.
    return text.contains("\xc2\xa7") ||
           std::ranges::any_of(text, [](unsigned char c) { return c < 32 || c == 127; });
}

Diagnostic diagnostic(std::string_view command, const CommandError& error, bool modern) {
    auto reason = Tag::compound();
    if (const auto* args = error.reason.find("with")) reason.set("with", *args);
    if (const auto* key = error.reason.find("translate")) reason.set("translate", *key);
    for (const char* hint : {"hoverEvent", "hover_event"})
        if (const auto* hover = error.reason.find(hint)) reason.set(hint, *hover);
    Diagnostic result{wrapped(std::move(reason)), {}};
    if (error.cursor) {
        auto cursor = std::min(*error.cursor, command.size());
        while (cursor && cursor < command.size() && continuation(command[cursor])) --cursor;
        result.context = suggestion(command, cursor, modern);
    }
    return result;
}
} // namespace circuit::view::command_feedback
