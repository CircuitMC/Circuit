// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/protocol/nbt.hpp>

namespace circuit::view::command_feedback {

inline protocol::nbt::Tag seed_reply(std::int64_t seed, bool modern) {
    using protocol::nbt::Tag;
    const auto wrap = [](std::string key, Tag value) {
        auto values = Tag::list(protocol::nbt::TagType::compound);
        values.push(std::move(value));
        auto message = Tag::compound();
        message.set("with", std::move(values));
        message.set("translate", Tag::string(std::move(key)));
        return message;
    };
    auto body = Tag::compound(), click = Tag::compound(), hover = Tag::compound(), hint = Tag::compound();
    const auto text = std::to_string(seed);
    click.set("action", Tag::string("copy_to_clipboard"));
    click.set("value", Tag::string(text));
    hint.set("translate", Tag::string("chat.copy.click"));
    if (modern) {
        hover.set("action", Tag::string("show_text"));
        hover.set("value", std::move(hint));
        body.set("click_event", std::move(click));
    } else {
        hover.set("contents", std::move(hint));
        hover.set("action", Tag::string("show_text"));
        body.set("hoverEvent", std::move(hover));
        body.set("clickEvent", std::move(click));
    }
    body.set("color", Tag::string("green"));
    body.set("insertion", Tag::string(text));
    body.set("text", Tag::string(text));
    if (modern) body.set("hover_event", std::move(hover));
    return wrap("commands.seed.success", wrap("chat.square_brackets", std::move(body)));
}

} // namespace circuit::view::command_feedback
