// SPDX-License-Identifier: AGPL-3.0-only
#include "command_echo.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "command_node.hpp"
#include "message_text.hpp"
#include "sessions.hpp"
#include <circuit/protocol/codec.hpp>
#include <algorithm>

namespace circuit::view {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

bool broadcast_reply(std::string_view key) {
    if (!key.starts_with("commands.")) return false;
    key.remove_prefix(9);
    if (key == "bossbar.get.value") return true;
    constexpr std::string_view silent[]{"attribute.", "banlist.", "drop.", "execute.", "forceload.list", "forceload.query",
                                        "help.", "jfr.", "list.", "locate.", "message.", "perf.", "random.", "save.saving", "seed.", "spectate.",
                                        "tag.list", "team.list", "tick.query", "version.", "waypoint.list", "whitelist.list", "whitelist.none"};
    if (std::ranges::any_of(silent, [&](auto prefix) { return key.starts_with(prefix); })) return false;
    return !key.contains(".query") && !key.contains(".get.") && !key.contains(".list.") && !key.contains(".failed");
}

Tag operator_line(Tag author, Tag reply) {
    auto with = Tag::list(TagType::compound);
    with.push(message_text::part(std::move(author)));
    with.push(message_text::part(std::move(reply)));
    auto line = command_feedback::translated("chat.type.admin", std::move(with));
    line.set("color", Tag::string("gray"));
    line.set("italic", Tag::boolean(true));
    return line;
}

void CommandEcho::send(net::ConnId to, std::span<const std::byte> packet) {
    protocol::Reader in(packet);
    if (to != caller_ || in.varint().value_or(-1) != audience_.system_chat) return out_.send(to, packet);
    auto reply = protocol::nbt::read_network(in);
    const auto* key = reply && reply->type() == TagType::compound ? reply->find("translate") : nullptr;
    if (!key || key->type() != TagType::string || !key->text().starts_with("commands.")) return out_.send(to, packet);
    // The minimal chat registry uses system messages for both sides of a whisper.
    if (key->text().starts_with("commands.message.display.")) return out_.send(to, packet);
    if (audience_.feedback && !audience_.feedback()) return;
    out_.send(to, packet);
    if (!broadcast_reply(key->text()) || !audience_.operators) return;
    const auto operators = audience_.operators();
    if (operators.empty()) return;
    const auto line = audience_.line(std::move(*reply));
    for (const auto id : operators) out_.send(id, line);
}

bool Sessions::unknown_command(const Player& sender, std::string_view text, net::Outbox& out) const {
    if (!config_.command_help || !operation_commands(*config_.command_help)) return false;
    const auto& scoped = config_.permission_help.at(permission(sender));
    const auto& nodes = (scoped ? scoped : config_.command_help)->nodes;
    const auto root = text.substr(0, text.find(' '));
    // The 1.21.8 tree declares /test for completion. Keep rejecting it
    // before planning while neither engine runs game tests.
    if (nodes.empty()) return false;
    if (root != "test" && std::ranges::any_of(nodes.front().children, [&](auto child) {
            return nodes.at(static_cast<std::size_t>(child)).name == root;
        })) return false;
    const bool modern = bundle_.protocol == 772;
    const auto reply = command_feedback::diagnostic(text, {command_feedback::translated("command.unknown.command"), 0}, modern);
    out.send(sender.id, wire_.system_chat(reply.message));
    if (reply.context) out.send(sender.id, wire_.system_chat(*reply.context));
    return true;
}

CommandEcho Sessions::echo(net::ConnId caller, net::Outbox& out) const {
    const auto id = wire_.ids().id(protocol::State::play, protocol::Bound::clientbound, "system_chat");
    if (!config_.command_help || !operation_commands(*config_.command_help)) return {out, caller, {{}, -1}};
    return {out, caller, {[this] { return gameplay::game_rule_value(bundle_, game_rules_, "sendCommandFeedback") != 0; }, id,
        [this, caller] {
            std::vector<net::ConnId> operators;
            for (const auto& [peer, player] : players_)
                if (peer != caller && current_roster(player) && permission(player) >= 1) operators.push_back(peer);
            return operators;
        },
        [this, caller](Tag reply) {
            const auto author = players_.find(caller);
            return wire_.system_chat(operator_line(author == players_.end() ? Tag::string("Server")
                : display_name(author->second, bundle_.protocol == 772), std::move(reply)));
        }}};
}
} // namespace circuit::view
