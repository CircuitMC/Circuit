// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "team_text.hpp"
#include "../server/command_target.hpp"
#include <circuit/protocol/framing.hpp>
#include <algorithm>
#include <array>
#include <chrono>

namespace circuit::view {

bool Sessions::chat(Player& sender, const server::Intent& intent, net::Outbox& out) {
    using protocol::nbt::Tag;
    const auto* message = std::get_if<server::intent::Chat>(&intent);
    if (!message && !std::holds_alternative<server::intent::Command>(intent)) return false;
    if (!current_roster(sender)) return false;
    if (sender.chat_visibility == 2) {
        auto error = Tag::compound();
        error.set("color", Tag::string("red"));
        error.set("translate", Tag::string("chat.disabled.options"));
        out.send(sender.id, wire_.system_chat(error));
        return true;
    }
    if (config_.verified_only) return authenticated_chat(sender, intent, out);
    // Commands retain the existing permission and dispatch path.
    if (!message) return false;
    const auto id = sender.id;
    if (command_feedback::illegal_chat_text(message->text)) {
        out.kick(id, "translate:multiplayer.disconnect.illegal_characters");
        leave(id, out);
        return true;
    }
    // Offline sessions have no signing key or signed message history.
    if (message->has_signature || !message->valid_empty_ack) {
        out.kick(id, "translate:multiplayer.disconnect.chat_validation_failed");
        leave(id, out);
        return true;
    }
    const bool indexed = wire_.protocol() == 772;
    const auto name = display_name(sender, indexed);
    const auto time = std::chrono::system_clock::now().time_since_epoch();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(time).count();
    net::Frame frame;
    std::uint32_t last = 0;
    for (auto& [peer, player] : players_) {
        if (!current_roster(player) || player.chat_visibility != 0) continue;
        if (!frame || last != player.chat_index) {
            last = player.chat_index;
            frame = out.share(wire_.player_chat(sender.profile.uuid, message->text, name, ms,
                                                static_cast<std::int32_t>(last)));
        }
        out.send(peer, frame);
        if (indexed) ++player.chat_index;
    }
    return true;
}
using message_text::Kind;
using message_text::expanded;
using message_text::minimal;
using protocol::nbt::Tag;

void Sessions::message_command(Player& sender, std::string_view text, net::Outbox& out,
                               const server::signed_chat::Delivery* verified) {
    if ((!config_.allow_local_commands && !config_.access && !verified && !(config_.verified_only && !config_.secure_chat)) ||
        !current_roster(sender) ||
        command_feedback::illegal_chat_text(text)) return;
    using namespace command_feedback;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](std::string key, std::optional<std::size_t> cursor = {}, Tag args = {}) {
        const auto error = diagnostic(text, {translated(std::move(key), std::move(args)), cursor}, modern);
        out.send(sender.id, wire_.system_chat(error.message));
        if (error.context) out.send(sender.id, wire_.system_chat(*error.context));
    };
    const auto split = text.find(' ');
    const auto root = text.substr(0, split);
    const bool team_chat = root == "teammsg" || root == "tm";
    const bool direct = !team_chat && root != "say" && root != "me";
    if (split == text.npos) return fail("command.unknown.command", text.size());
    const auto span = direct ? server::player_target_size(text.substr(split + 1)) : 0;
    const auto end = !direct ? split : span == text.npos ? text.npos : text.find(' ', split + 1 + span);
    if (end == text.npos) return fail("command.unknown.command", text.size());
    if (end + 1 == text.size()) return fail("command.unknown.argument", end);
    const auto argument = text.substr(end + 1);
    const auto name = [&](const Player& p) { return display_name(p, modern); };
    std::optional<std::vector<server::CommandPlayer>> roster;
    const auto player = [&](contracts::PlayerKey key) -> const Player& {
        return players_.at(online_.at({key.hi, key.lo}));
    };
    const auto select = [&](std::string_view selector) {
        // The roster serves every selector of this message.
        if (!roster) roster = command_roster({});
        const auto target = server::compact_player_target(selector);
        return server::match_player_selector(target, sender.key(), *roster, true, true, {}, selector_scores(target));
    };

    std::vector<const Player*> targets;
    if (direct) {
        const auto token = text.substr(split + 1, end - split - 1);
        if (token.starts_with('@')) {
            if (permission(sender) < 2) return fail("argument.entity.selector.not_allowed", split + 1);
            if (token.size() > 1 && !std::string_view("apnres").contains(token[1]) && static_cast<unsigned char>(token[1]) < 128)
                return fail("argument.entity.selector.unknown", split + 2, strings({token.substr(0, 2)}));
            const auto group = select(token);
            if (!group) return fail("command.unknown.argument", split + 1);
            for (auto* entry : *group) targets.push_back(&player(entry->key));
        } else if (const auto* target = command_target(sender, token)) targets.push_back(target);
        if (targets.empty() || !std::ranges::all_of(targets, [&](auto* p) { return current_roster(*p); }))
            return fail("argument.entity.notfound.player");
    }

    // Only player selectors can be resolved here. Keep literal spans, including
    // spaces, and reject invalid selections before sending to any participant.
    std::vector<Tag> pieces;
    std::string_view prefix;
    std::size_t cursor{}, bytes{};
    const auto too_large = [&] {
        out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text("Message too large.", "red")));
    };
    for (auto at = permission(sender) >= 2 ? argument.find('@') : argument.npos; at != argument.npos; at = argument.find('@', at)) {
        if (at + 1 == argument.size() || !std::string_view("apnres").contains(argument[at + 1])) {
            ++at;
            continue;
        }
        auto after = at + 2;
        if (after < argument.size() && argument[after] == '[') {
            const auto size = server::player_target_size(argument.substr(at));
            if (size == argument.npos) return fail("command.unknown.argument", end + 1 + at);
            after = at + size;
        }
        const auto group = select(argument.substr(at, after - at));
        if (!group) return fail("command.unknown.argument", end + 1 + at);
        if (!cursor) prefix = argument.substr(0, at);
        else if (at > cursor) pieces.push_back(Tag::string(std::string(argument.substr(cursor, at - cursor))));
        std::vector<Tag> names;
        for (const auto* entry : *group) {
            const auto& p = player(entry->key);
            if (!current_roster(p)) return fail("argument.entity.notfound.player");
            if (!names.empty()) {
                auto separator = Tag::compound();
                separator.set("color", Tag::string("gray"));
                separator.set("text", Tag::string(", "));
                names.push_back(std::move(separator));
            }
            auto component = name(p);
            protocol::Writer encoded;
            protocol::nbt::write_network(encoded, component);
            bytes += encoded.size();
            if (bytes > protocol::FrameLimits{}.max_frame / 2) return too_large();
            names.push_back(std::move(component));
        }
        if (names.empty()) pieces.push_back(Tag::string(""));
        else if (names.size() == 1) pieces.push_back(std::move(names.front()));
        else pieces.push_back(expanded("", std::move(names)));
        cursor = at = after;
    }
    if (cursor && cursor < argument.size()) pieces.push_back(Tag::string(std::string(argument.substr(cursor))));
    const auto body = cursor ? expanded(prefix, std::move(pieces)) : Tag::string(std::string(argument));
    const auto source = name(sender);
    if (verified) {
        const auto* decorated = cursor ? &body : nullptr;
        const auto send = [&](net::ConnId recipient, Kind kind, const Tag* target = nullptr) {
            auto& player = players_.at(recipient);
            send_signed(player, sender, *verified, source, out, kind, target, decorated);
        };
        if (team_chat) {
            const auto* group = scores_ ? scores_->board().team_for(sender.profile.name) : nullptr;
            if (!group) return fail("commands.teammsg.failed.noteam");
            const auto target = team_text::label(scores_->board().membership(sender.profile.name), *group, modern, true);
            for (const auto id : listing_order_) {
                if (!group->members.contains(players_.at(id).profile.name)) continue;
                send(id, id == sender.id ? Kind::team_outgoing : Kind::team_incoming, &target);
            }
        } else if (direct) {
            for (const auto* recipient : targets) {
                const auto target = name(*recipient);
                send(sender.id, Kind::outgoing, &target);
                send(recipient->id, Kind::incoming);
            }
        } else {
            for (const auto id : listing_order_) send(id, root == "me" ? Kind::action : Kind::announce);
        }
        return;
    }
    const auto encode = [&](bool standard, Kind kind, const Tag* target = nullptr) {
        return standard ? wire_.command_chat(kind, body, source, target)
                        : wire_.system_chat(minimal(kind, body, source, target));
    };
    const auto standard = [&](net::ConnId id) { return view_.columns().standard_registry(id); };

    // The incoming message is common to every reader with the same registry.
    // Prepare each private echo first. An oversized fan-out never sends a prefix.
    std::array<net::Frame, 2> shared;
    const auto deliver = [&](const Player& p, Kind kind) {
        if (!current_roster(p) || p.chat_visibility != 0) return;
        const bool full = standard(p.id);
        auto& frame = shared[full];
        if (!frame) frame = out.share(encode(full, kind));
        out.send(p.id, frame);
    };
    if (team_chat) {
        const auto* group = scores_ ? scores_->board().team_for(sender.profile.name) : nullptr;
        if (!group) return fail("commands.teammsg.failed.noteam");
        const auto target = team_text::label(scores_->board().membership(sender.profile.name), *group, modern, true);
        for (const auto id : listing_order_) {
            const auto& peer = players_.at(id);
            if (!current_roster(peer) || peer.chat_visibility != 0 || !group->members.contains(peer.profile.name))
                continue;
            const bool full = standard(peer.id);
            if (peer.id == sender.id) out.send(peer.id, encode(full, Kind::team_outgoing, &target));
            else {
                auto& frame = shared[full];
                if (!frame) frame = out.share(encode(full, Kind::team_incoming, &target));
                out.send(peer.id, frame);
            }
        }
        return;
    }
    if (!direct) {
        const auto kind = root == "me" ? Kind::action : Kind::announce;
        for (const auto id : listing_order_) deliver(players_.at(id), kind);
        return;
    }
    std::vector<net::Bytes> echoes;
    if (sender.chat_visibility == 0) {
        const bool full = standard(sender.id);
        std::size_t remaining = protocol::FrameLimits{}.max_uncompressed;
        for (const auto* p : targets) {
            const auto target = name(*p);
            auto echo = encode(full, Kind::outgoing, &target);
            if (echo.size() > remaining) return too_large();
            remaining -= echo.size();
            echoes.push_back(std::move(echo));
        }
    }
    for (std::size_t i = 0; i < targets.size(); ++i) {
        if (!echoes.empty()) out.send(sender.id, echoes[i]);
        deliver(*targets[i], Kind::incoming);
    }
}

} // namespace circuit::view
