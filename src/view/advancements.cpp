// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <circuit/protocol/nbt_list.hpp>
#include "command_feedback.hpp"
#include "../server/item_text.hpp"
#include "../server/server_data.hpp"

namespace circuit::view {
using namespace command_feedback;

protocol::nbt::Tag Sessions::advancement_name(const server::BookAdvancement& entry) const {
    if (!entry.display) return Tag::string(entry.id);
    const auto& display = *entry.display;
    auto label = server::item_metadata::display_text(display.title, bundle_.protocol);
    if (label.type() != TagType::compound) {
        auto text = Tag::compound();
        text.set("text", std::move(label));
        label = std::move(text);
    }
    const bool modern = bundle_.protocol == 772;
    const auto color = Tag::string(display.frame == 1 ? "dark_purple" : "green");
    auto tooltip = label;
    // A title of its own color keeps it, and the description below follows.
    if (!tooltip.find("color")) tooltip.set("color", color);
    std::vector<Tag> lines;
    if (const auto* extra = tooltip.find("extra"))
        for (const auto& part : extra->items()) lines.push_back(protocol::nbt::list_element(part));
    lines.push_back(Tag::string("\n"));
    lines.push_back(server::item_metadata::display_text(display.description, bundle_.protocol));
    tooltip.set("extra", protocol::nbt::list_elements(std::move(lines)));
    auto hover = Tag::compound();
    hover.set("action", Tag::string("show_text"));
    hover.set(modern ? "value" : "contents", std::move(tooltip));
    label.set(modern ? "hover_event" : "hoverEvent", std::move(hover));
    auto with = Tag::list(TagType::compound);
    with.push(std::move(label));
    auto name = translated("chat.square_brackets", std::move(with));
    name.set("color", color);
    return name;
}

void Sessions::announce_advancement(const Player& p, const server::BookAdvancement& entry, net::Outbox& out) {
    if (!entry.display || !entry.display->announce ||
        !gameplay::game_rule_value(bundle_, game_rules_, "announceAdvancements")) return;
    const auto frame = entry.display->frame;
    const auto message = frame == 1 ? "chat.type.advancement.challenge" :
                         frame == 2 ? "chat.type.advancement.goal" : "chat.type.advancement.task";
    auto args = Tag::list(TagType::compound);
    args.push(display_name(p, bundle_.protocol == 772));
    args.push(advancement_name(entry));
    const auto packet = out.share(wire_.system_chat(translated(message, std::move(args))));
    for (const auto& [id, receiver] : players_)
        if (receiver.chat_visibility != 2 && current_roster(receiver)) out.send(id, packet);
}

void Sessions::advancement_update(const Player& p, Client& c, net::Outbox& out, bool notify) {
    const auto& book = *config_.data->recipe_book;
    if (!book.journal) return;
    auto& state = books_.at(p.profile.uuid);
    if (state.changed.empty() && (c.advancement_sync || state.acquired.empty())) return;
    auto change = server::advancement_changes(book, state, c.visible_advancements, !c.advancement_sync);
    state.changed.clear();
    if (change.empty()) return;
    change.notify = notify;
    out.send(p.id, wire_.update_advancements(book, state, change, [&](auto i) { return item_number(i); }));
    c.advancement_sync = true;
}

void Sessions::advancement_tab(const Player& p, std::string_view id, net::Outbox& out) {
    const auto& book = *config_.data->recipe_book;
    if (!book.journal) return;
    const auto it = book.advancement_ids.find(id);
    if (it == book.advancement_ids.end()) return;
    const auto& entry = book.advancements[it->second];
    auto& current = clients_.at(p.id).advancement_tab;
    std::optional<std::size_t> next;
    if (!entry.previous && entry.display) next = it->second;
    if (current == next) return;
    current = next;
    out.send(p.id, wire_.select_advancements_tab(next ? std::optional<std::string_view>{entry.id} : std::nullopt));
}

} // namespace circuit::view
