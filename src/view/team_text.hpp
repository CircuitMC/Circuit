// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "message_text.hpp"
#include "../server/styled_literal.hpp"
#include <circuit/gameplay/scoreboard.hpp>

namespace circuit::view::team_text {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
using Team = gameplay::Scoreboard::Team;

inline void color(Tag& result, const Team& team) {
    if (team.color < 16) result.set("color", Tag::string(std::string(contracts::team_colors[team.color])));
}

inline Tag label(std::string_view key, const Team& team, bool modern, bool chat) {
    const auto hover = [modern](Tag content) {
        auto event = Tag::compound();
        if (!modern) event.set("contents", std::move(content));
        event.set("action", Tag::string("show_text"));
        if (modern) event.set("value", std::move(content));
        return event;
    };
    const auto id = Tag::string(std::string(key));
    auto name = Tag::compound();
    if (!modern) name.set("hoverEvent", hover(id));
    name.set("insertion", id);
    auto text = server::styled_literal(team.display);
    if (text.type() == TagType::string) name.set("text", std::move(text));
    else for (std::size_t i = 0; i < text.keys().size(); ++i) // the team's id wins over what the name inserts or shows
        if (const auto& own = text.keys()[i]; own != "insertion" && own != "hoverEvent") name.set(own, text.items()[i]);
    if (modern) name.set("hover_event", hover(id));
    auto with = Tag::list(TagType::compound);
    with.push(std::move(name));
    auto result = Tag::compound();
    auto hint = command_feedback::translated("chat.type.team.hover");
    if (chat && !modern) result.set("hoverEvent", hover(std::move(hint)));
    result.set("with", std::move(with));
    if (chat) {
        auto click = Tag::compound();
        click.set("action", Tag::string("suggest_command"));
        click.set(modern ? "command" : "value", Tag::string("/teammsg "));
        result.set(modern ? "click_event" : "clickEvent", std::move(click));
    }
    color(result, team);
    if (chat && modern) result.set("hover_event", hover(std::move(hint)));
    result.set("translate", Tag::string("chat.square_brackets"));
    return result;
}
} // namespace circuit::view::team_text
