// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <algorithm>
#include <chrono>

namespace circuit::view {
namespace {
bool illegal_chat_text(std::string_view text) {
    // The wire reader already checked UTF-8 and the UTF-16 length.
    return text.contains("\xc2\xa7") ||
           std::ranges::any_of(text, [](unsigned char c) { return c < 32 || c == 127; });
}
} // namespace

bool Sessions::chat(Player& sender, const server::Intent& intent, net::Outbox& out) {
    using protocol::nbt::Tag;
    const auto* message = std::get_if<server::intent::Chat>(&intent);
    if (!message && !std::holds_alternative<server::intent::Command>(intent)) return false;
    if (!offline_roster(sender)) return false;
    if (sender.chat_visibility == 2) {
        auto error = Tag::compound();
        error.set("color", Tag::string("red"));
        error.set("translate", Tag::string("chat.disabled.options"));
        out.send(sender.id, wire_.system_chat(error));
        return true;
    }
    // Commands retain the existing permission and dispatch path.
    if (!message) return false;
    const auto id = sender.id;
    if (illegal_chat_text(message->text)) {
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
        if (!offline_roster(player) || player.chat_visibility != 0) continue;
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
} // namespace circuit::view
