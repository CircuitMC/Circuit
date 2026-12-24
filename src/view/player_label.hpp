// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "team_text.hpp"

namespace circuit::view {
inline protocol::nbt::Tag team_decoration(const gameplay::Scoreboard::Team& team, protocol::nbt::Tag name) {
    using protocol::nbt::Tag;
    auto style = Tag::compound();
    team_text::color(style, team);
    std::vector<Tag> parts;
    // An empty prefix and suffix keep their places.
    parts.push_back(server::styled_literal(team.prefix));
    parts.push_back(std::move(name));
    parts.push_back(server::styled_literal(team.suffix));
    auto wrapped = message_text::expanded("", std::move(parts));
    style.set("extra", *wrapped.find("extra"));
    return style;
}

// A player's name as commands show it: with the team's color, prefix and
// suffix when the player has a team.
inline protocol::nbt::Tag player_label(const gameplay::Scoreboard* board, protocol::Uuid id, const std::string& name, bool modern) {
    using protocol::nbt::Tag;
    const auto* team = board ? board->team_for(name) : nullptr;
    if (!team) return command_feedback::display_player(id, name, modern);
    const auto style = team_decoration(*team, Tag::string(name));
    return command_feedback::display_player(id, name, modern, &style);
}

// The same for any other entity, whose holder name is its UUID. `label` is
// the undecorated name with its hover event and insertion.
inline protocol::nbt::Tag entity_label(const gameplay::Scoreboard* board, protocol::Uuid id, protocol::nbt::Tag label) {
    using protocol::nbt::Tag;
    const auto* team = board ? board->team_for(id.text()) : nullptr;
    if (!team || label.type() != protocol::nbt::TagType::compound) return label;
    auto outer = Tag::compound(), inner = Tag::compound();
    for (std::size_t i = 0; i < label.keys().size(); ++i) {
        const auto& key = label.keys()[i];
        const bool link = key == "hoverEvent" || key == "hover_event" || key == "insertion";
        (link ? outer : inner).set(key, label.items()[i]);
    }
    if (const auto* text = inner.find("text"); text && inner.keys().size() == 1) inner = Tag(*text);
    const auto style = team_decoration(*team, std::move(inner));
    for (std::size_t i = 0; i < style.keys().size(); ++i) outer.set(style.keys()[i], style.items()[i]);
    outer.set("text", Tag::string(""));
    return outer;
}
} // namespace circuit::view
