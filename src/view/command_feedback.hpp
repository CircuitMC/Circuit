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

inline Tag function_result(std::string_view id, std::int32_t number) {
    auto name = Tag::compound(), value = Tag::compound();
    name.set("", Tag::string(std::string(id)));
    value.set("", Tag::int_(number));
    auto args = Tag::list(protocol::nbt::TagType::compound);
    args.push(std::move(name));
    args.push(std::move(value));
    return translated("commands.function.result", std::move(args));
}

inline Tag display_player(protocol::Uuid id, const std::string& name, bool modern, const Tag* decoration = nullptr) {
    auto uuid = Tag::int_array({static_cast<std::int32_t>(id.high >> 32), static_cast<std::int32_t>(id.high),
                               static_cast<std::int32_t>(id.low >> 32), static_cast<std::int32_t>(id.low)});
    auto result = Tag::compound(), click = Tag::compound(), hover = Tag::compound();
    click.set("action", Tag::string("suggest_command"));
    click.set(modern ? "command" : "value", Tag::string("/tell " + name + " "));
    if (modern) {
        hover.set("name", Tag::string(name));
        hover.set("action", Tag::string("show_entity"));
        hover.set("id", Tag::string("minecraft:player"));
        hover.set("uuid", std::move(uuid));
        result.set("click_event", std::move(click));
    } else {
        auto contents = Tag::compound();
        contents.set("name", Tag::string(name));
        contents.set("id", std::move(uuid));
        contents.set("type", Tag::string("minecraft:player"));
        hover.set("contents", std::move(contents));
        hover.set("action", Tag::string("show_entity"));
        result.set("hoverEvent", std::move(hover));
        result.set("clickEvent", std::move(click));
    }
    if (decoration)
        for (std::size_t i = 0; i < decoration->keys().size(); ++i)
            result.set(decoration->keys()[i], decoration->items()[i]);
    result.set("insertion", Tag::string(name));
    result.set("text", Tag::string(decoration ? "" : name));
    if (modern) result.set("hover_event", std::move(hover));
    return result;
}

inline Tag entity_label(protocol::Uuid id, std::string_view kind, bool modern, const Tag& label) {
    auto uuid = Tag::int_array({static_cast<std::int32_t>(id.high >> 32), static_cast<std::int32_t>(id.high),
                                static_cast<std::int32_t>(id.low >> 32), static_cast<std::int32_t>(id.low)});
    const std::string type(kind);
    auto tag = Tag::compound();
    auto hover = Tag::compound();
    auto name = label;
    if (modern) {
        hover.set("name", std::move(name));
        hover.set("action", Tag::string("show_entity"));
        hover.set("id", Tag::string("minecraft:" + type));
        hover.set("uuid", std::move(uuid));
        tag.set("insertion", Tag::string(id.text()));
        tag.set("hover_event", std::move(hover));
    } else {
        auto contents = Tag::compound();
        contents.set("name", std::move(name));
        contents.set("id", std::move(uuid));
        contents.set("type", Tag::string("minecraft:" + type));
        hover.set("contents", std::move(contents));
        hover.set("action", Tag::string("show_entity"));
        tag.set("hoverEvent", std::move(hover));
        tag.set("insertion", Tag::string(id.text()));
    }
    if (label.type() == TagType::string) tag.set("text", label);
    else for (std::size_t i = 0; i < label.keys().size(); ++i)
        tag.set(label.keys()[i], label.items()[i]);
    return tag;
}

// The name alone, without what the chat shows on it or does with it.
inline Tag plain_name(const Tag& shown) {
    if (shown.type() != TagType::compound) return shown;
    auto plain = Tag::compound();
    for (const auto& key : shown.keys())
        if (key != "clickEvent" && key != "hoverEvent" && key != "click_event" && key != "hover_event" && key != "insertion")
            plain.set(key, *shown.find(key));
    const auto* text = plain.find("text");
    return text && plain.keys().size() == 1 ? *text : plain;
}

inline Tag entity_name(protocol::Uuid id, std::string_view kind, bool modern, std::string translation = {}) {
    if (translation.empty()) translation = "entity.minecraft." + std::string(kind);
    return entity_label(id, kind, modern, translated(std::move(translation)));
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
