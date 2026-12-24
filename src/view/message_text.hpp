// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_feedback.hpp"
#include "../server/wire.hpp"
#include <algorithm>

namespace circuit::view::message_text {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using Kind = server::Wire::CommandChat;

inline Tag part(Tag field) {
    if (field.type() == TagType::compound) return field;
    auto wrapper = Tag::compound();
    wrapper.set("", std::move(field));
    return wrapper;
}

inline Tag expanded(std::string_view prefix, std::vector<Tag> parts) {
    const bool plain = std::ranges::all_of(parts, [](const auto& p) { return p.type() == TagType::string; });
    auto children = Tag::list(plain ? TagType::string : TagType::compound);
    for (auto& piece : parts) children.push(plain ? std::move(piece) : part(std::move(piece)));
    auto result = Tag::compound();
    result.set("extra", std::move(children));
    result.set("text", Tag::string(std::string(prefix)));
    return result;
}

// A client with only minecraft:chat cannot interpret the command holders.
// Send the corresponding translated component without a registry reference.
inline Tag minimal(Kind kind, const Tag& text, const Tag& sender, const Tag* target) {
    auto args = Tag::list(TagType::compound);
    args.push(part(target ? *target : sender));
    if (kind == Kind::team_incoming || kind == Kind::team_outgoing) {
        args.push(part(sender));
        args.push(part(text));
        return command_feedback::translated(kind == Kind::team_incoming ? "chat.type.team.text" :
                                                                          "chat.type.team.sent", std::move(args));
    }
    args.push(part(text));
    const auto key = kind == Kind::announce ? "chat.type.announcement" :
                     kind == Kind::action ? "chat.type.emote" :
                     kind == Kind::incoming ? "commands.message.display.incoming" : "commands.message.display.outgoing";
    auto result = command_feedback::translated(key, std::move(args));
    if (kind == Kind::outgoing || kind == Kind::incoming) {
        result.set("color", Tag::string("gray"));
        result.set("italic", Tag::boolean(true));
    }
    return result;
}
} // namespace circuit::view::message_text
