// SPDX-License-Identifier: AGPL-3.0-only
#include "command_help.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "sessions.hpp"
#include <circuit/protocol/framing.hpp>

namespace circuit::view {
namespace {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

Tag count(std::int32_t value) {
    auto field = Tag::compound();
    field.set("", Tag::int_(value));
    return field;
}

Tag identifier(const Sessions::Player& player) {
    auto component = Tag::compound();
    auto fields = Tag::list(TagType::string);
    fields.push(Tag::string(player.profile.name));
    fields.push(Tag::string(player.profile.uuid.text()));
    component.set("with", std::move(fields));
    component.set("translate", Tag::string("commands.list.nameAndId"));
    return component;
}
} // namespace

void Sessions::directory_command(const Player& sender, std::string_view text, net::Outbox& out) const {
    const auto& filtered = config_.permission_help.at(permission(sender));
    const auto& help = filtered ? filtered : config_.command_help;
    if ((!config_.allow_local_commands && !config_.access) || !help || command_feedback::illegal_chat_text(text)) return;
    const bool modern = bundle_.protocol == 772;
    const auto fail = [&](std::string key, std::optional<std::size_t> cursor = {}) {
        using namespace command_feedback;
        const auto error = diagnostic(text, {translated(std::move(key)), cursor}, modern);
        out.send(sender.id, wire_.system_chat(error.message));
        if (error.context) out.send(sender.id, wire_.system_chat(*error.context));
    };
    if (text == "list " || text == "help ") return fail("command.unknown.argument", 4);
    if (text == "help" || text.starts_with("help ")) {
        const auto path = text.size() > 4 ? text.substr(5) : std::string_view{};
        const auto lines = command_usage(*help, path);
        if (!lines) return fail("commands.help.failed");
        for (const auto& line : *lines) out.send(sender.id, wire_.system_chat(Tag::string(line)));
        return;
    }
    const bool ids = text == "list uuids";
    if (!ids && text != "list") {
        const auto cursor = text.starts_with("list uuids ") ? (text.size() > 11 ? 11 : 10) : 5;
        return fail("command.unknown.argument", cursor);
    }

    // The local operator sees the connected roster in join order. The
    // server-list sample has a different purpose and may be anonymized.
    auto items = Tag::list(TagType::compound);
    for (const auto id : listing_order_) {
        if (!items.items().empty()) {
            auto separator = Tag::compound();
            separator.set("color", Tag::string("gray"));
            separator.set("text", Tag::string(", "));
            items.push(std::move(separator));
        }
        const auto& target = players_.at(id);
        items.push(ids ? identifier(target) : display_name(target, modern));
    }
    auto list = Tag::compound();
    if (items.items().size() == 1) list = Tag(items.items().front());
    else {
        list.set("extra", std::move(items));
        list.set("text", Tag::string(""));
    }
    auto fields = Tag::list(TagType::compound);
    fields.push(count(static_cast<std::int32_t>(listing_order_.size())));
    fields.push(count(config_.max_players));
    fields.push(std::move(list));
    auto reply = Tag::compound();
    reply.set("with", std::move(fields));
    reply.set("translate", Tag::string("commands.list.players"));
    const auto packet = wire_.system_chat(reply);
    // Leave framing and optional compression overhead below the transport
    // limit. Never emit a partial list, or close a large server's connection.
    if (packet.size() > (protocol::FrameLimits{}.max_frame + 1) / 2)
        return out.send(sender.id, wire_.system_chat(protocol::nbt::colored_text("Player list too large.", "red")));
    out.send(sender.id, packet);
}

} // namespace circuit::view
