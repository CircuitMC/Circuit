// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "../server/command_target.hpp"
#include <circuit/protocol/codec.hpp>
#include <chrono>

namespace circuit::view {
namespace {
using namespace server::signed_chat;
std::int64_t epoch_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool public_message(std::string_view root) {
    return root == "me" || root == "msg" || root == "tell" || root == "w" || root == "tm" || root == "teammsg";
}

std::optional<std::string_view> content(std::string_view command, std::string_view root) {
    if (!public_message(root) && root != "say") return {};
    auto split = command.find(' ');
    if (split != command.npos && (root == "msg" || root == "tell" || root == "w")) {
        const auto target = server::player_target_size(command.substr(split + 1));
        if (target == command.npos) return {};
        split += 1 + target;
    }
    if (split == command.npos || split + 1 >= command.size() || command[split] != ' ') return {};
    return command.substr(split + 1);
}
} // namespace

void Sessions::update_chat_key(Player& player, protocol::Reader& fields, net::Outbox& out) {
    auto& client = clients_.at(player.id);
    auto profile = read_profile(fields);
    auto& previous = player.profile.chat_session;
    if (profile && previous && *profile == *previous) return;
    if (profile && client.conversation && config_.chat_trust &&
        (!previous || profile->expires_ms >= previous->expires_ms)) {
        auto chain = Chain::start(*config_.chat_trust, player.profile.uuid, std::move(*profile), epoch_ms());
        if (chain) {
            previous = std::make_shared<Profile>(chain->profile());
            client.conversation->chain = std::move(chain);
            broadcast(wire_.player_chat_session(player.profile.uuid, *previous), out);
            return;
        }
    }
    out.kick(player.id, "translate:multiplayer.disconnect.invalid_public_key_signature");
    leave(player.id, out);
}

void Sessions::acknowledge_chat(Player& player, protocol::Reader& fields, net::Outbox& out) {
    const auto count = fields.varint();
    const auto& conversation = clients_.at(player.id).conversation;
    if (count && !fields.remaining() && conversation && conversation->history.advance(*count)) return;
    out.kick(player.id, "translate:multiplayer.disconnect.chat_validation_failed");
    leave(player.id, out);
}

void Sessions::send_signed(Player& recipient, const Player& sender, const Delivery& message,
                           const protocol::nbt::Tag& display, net::Outbox& out,
                           std::optional<server::Wire::CommandChat> kind, const protocol::nbt::Tag* target,
                           const protocol::nbt::Tag* decorated) {
    if (recipient.chat_visibility != 0) return;
    auto& conversation = clients_.at(recipient.id).conversation;
    if (!conversation || !conversation->history.deliver(message.signature)) {
        // The disconnect event removes this player after fan-out finishes.
        out.kick(recipient.id, "translate:multiplayer.disconnect.too_many_pending_chats");
        return;
    }
    out.send(recipient.id, wire_.signed_player_chat(sender.profile.uuid, message,
        static_cast<std::int32_t>(recipient.chat_index), display, kind, target, decorated));
    if (bundle_.protocol == 772) ++recipient.chat_index;
}

bool Sessions::authenticated_chat(Player& sender, const server::Intent& intent, net::Outbox& out) {
    const auto* message = std::get_if<server::intent::Chat>(&intent);
    const auto* command = std::get_if<server::intent::Command>(&intent);
    if (!message && !command) return false;
    const auto& envelope = message ? message->envelope : command->envelope;
    const std::string_view text = message ? message->text : command->text;
    const auto fail = [&](std::string_view why = "translate:multiplayer.disconnect.chat_validation_failed") {
        out.kick(sender.id, std::string(why));
        leave(sender.id, out);
        return true;
    };
    if (command_feedback::illegal_chat_text(text)) return fail("translate:multiplayer.disconnect.illegal_characters");
    const auto root = command ? text.substr(0, text.find(' ')) : std::string_view{};
    const auto part = message ? std::optional{text} : content(text, root);
    if (!envelope && !part) return false;
    auto& conversation = *clients_.at(sender.id).conversation;
    const auto unsigned_input = !envelope || (!envelope->signature && envelope->arguments.empty());
    if (!envelope && message) return fail();
    auto seen = envelope ? conversation.history.apply(envelope->ack) : std::optional{std::vector<Reference>{}};
    if (!seen) return fail();
    if (!part) {
        if (!unsigned_input) return fail();
        return false;
    }
    if (!conversation.chain && !config_.secure_chat && unsigned_input) {
        if (command) {
            if (public_message(root) || (root == "say" && permission(sender) >= 2)) message_command(sender, text, out);
            return true;
        }
        const auto name = display_name(sender, bundle_.protocol == 772);
        const auto now = epoch_ms();
        for (auto& [id, player] : players_) {
            if (player.chat_visibility != 0) continue;
            out.send(id, wire_.player_chat(sender.profile.uuid, *part, name, now,
                                           static_cast<std::int32_t>(player.chat_index)));
            if (bundle_.protocol == 772) ++player.chat_index;
        }
        return true;
    }
    if (!envelope) return fail();
    Reference signature = envelope->signature;
    if (command) {
        if (envelope->arguments.size() != 1 || envelope->arguments.front().name != (root == "me" ? "action" : "message")) return fail();
        signature = std::make_shared<Signature>(envelope->arguments.front().signature);
    }
    const auto units = protocol::utf16_units(*part);
    if (!conversation.chain || !signature || !units || *units > 256) return fail();
    const auto index = conversation.chain->accept(*part, envelope->timestamp_ms, envelope->salt, *seen,
                                                   *signature, epoch_ms());
    if (!index) return fail();
    Delivery delivery{std::string(*part), *index, envelope->timestamp_ms, envelope->salt,
                      std::move(signature), std::move(*seen)};
    if (command) {
        if (public_message(root) || (root == "say" && permission(sender) >= 2)) message_command(sender, text, out, &delivery);
        return true;
    }
    const auto display = display_name(sender, bundle_.protocol == 772);
    for (auto& [_, player] : players_) send_signed(player, sender, delivery, display, out);
    return true;
}
} // namespace circuit::view
