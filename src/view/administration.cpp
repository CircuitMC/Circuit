// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_echo.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "../server/access_command.hpp"
#include "../server/command_target.hpp"
#include <algorithm>
#include <chrono>
#include <format>
#include <set>

namespace circuit::view {
namespace {
using namespace command_feedback;
using namespace server::access;

Tag feedback(const Reply& reply, bool modern) {
    if (reply.count && reply.arguments.empty()) return numeric_arguments(reply.key, {*reply.count}, modern);
    auto values = Tag::list(reply.count ? TagType::compound : TagType::string);
    const auto push = [&](Tag item) {
        if (!reply.count) { values.push(std::move(item)); return; }
        auto wrapper = Tag::compound();
        wrapper.set("", std::move(item));
        values.push(std::move(wrapper));
    };
    if (reply.count) push(Tag::int_(*reply.count));
    for (const auto& text : reply.arguments) {
        if (text.size() > 16384) return red_line(translated("commands.generic.failed"));
        push(Tag::string(text));
    }
    return translated(reply.key, std::move(values));
}

// The English texts of the official server log.
std::string console_text(const Reply& reply) {
    const std::string_view key = reply.key;
    const auto text = [&](std::size_t i) { return i < reply.arguments.size() ? reply.arguments[i] : std::string{}; };
    const auto count = reply.count.value_or(0);
    if (key == "commands.op.success") return std::format("Made {} a server operator", text(0));
    if (key == "commands.op.failed") return "Nothing changed. The player already is an operator";
    if (key == "commands.deop.success") return std::format("Made {} no longer a server operator", text(0));
    if (key == "commands.deop.failed") return "Nothing changed. The player is not an operator";
    if (key == "commands.whitelist.add.success") return std::format("Added {} to the whitelist", text(0));
    if (key == "commands.whitelist.add.failed") return "Player is already whitelisted";
    if (key == "commands.whitelist.remove.success") return std::format("Removed {} from the whitelist", text(0));
    if (key == "commands.whitelist.remove.failed") return "Player is not whitelisted";
    if (key == "commands.whitelist.none") return "There are no whitelisted players";
    if (key == "commands.whitelist.list") return std::format("There are {} whitelisted player(s): {}", count, text(0));
    if (key == "commands.whitelist.enabled") return "Whitelist is now turned on";
    if (key == "commands.whitelist.disabled") return "Whitelist is now turned off";
    if (key == "commands.whitelist.alreadyOn") return "Whitelist is already turned on";
    if (key == "commands.whitelist.alreadyOff") return "Whitelist is already turned off";
    if (key == "commands.whitelist.reloaded") return "Reloaded the whitelist";
    if (key == "commands.kick.success") return std::format("Kicked {}: {}", text(0), text(1).empty() ? "Kicked by an operator" : text(1));
    if (key == "commands.ban.success") return std::format("Banned {}: {}", text(0), text(1));
    if (key == "commands.ban.failed") return "Nothing changed. The player is already banned";
    if (key == "commands.banip.success") return std::format("Banned IP {}: {}", text(0), text(1));
    if (key == "commands.banip.failed") return "Nothing changed. That IP is already banned";
    if (key == "commands.banip.info") return std::format("This ban affects {} player(s): {}", count, text(0));
    if (key == "commands.pardon.success") return std::format("Unbanned {}", text(0));
    if (key == "commands.pardon.failed") return "Nothing changed. The player isn't banned";
    if (key == "commands.pardonip.success") return std::format("Unbanned IP {}", text(0));
    if (key == "commands.pardonip.failed") return "Nothing changed. That IP isn't banned";
    if (key == "commands.banlist.none") return "There are no bans";
    if (key == "commands.banlist.list") return std::format("There are {} ban(s):", count);
    if (key == "commands.banlist.entry") return std::format("{} was banned by {}: {}", text(0), text(1), text(2));
    if (key == "commands.setidletimeout.success.disabled") return "The player idle timeout is now disabled";
    if (key == "commands.setidletimeout.success") return std::format("The player idle timeout is now {} minute(s)", count);
    if (key == "argument.player.unknown") return "That player does not exist";
    if (key == "argument.entity.notfound.player") return "No player was found";
    if (key == "commands.banip.invalid" || key == "commands.pardonip.invalid")
        return key.contains("pardon") ? "Invalid IP address" : "Invalid IP address or unknown player";
    if (key == "commands.generic.failed") return "Could not update the access list";
    return "Invalid command arguments";
}
} // namespace

std::uint8_t Sessions::permission(const Player& player) const {
    if (config_.allow_local_commands) return 4;
    if (!config_.access || (!player.verified && !config_.local_operators)) return 0;
    return config_.access->level(player.profile.uuid);
}

std::optional<contracts::SpawnGuard> Sessions::spawn_guard(const Player& player, const runtime::Engine& engine) const {
    if (!config_.spawn_protection || player.dimension != contracts::DimensionId::overworld || !config_.access ||
        config_.allow_local_commands) return std::nullopt;
    const auto& operators = config_.access->entries().operators;
    if (operators.empty() || (operators.contains(player.profile.uuid) && (player.verified || config_.local_operators))) return std::nullopt;
    const auto& moved = engine.globals().world_spawn;
    const auto center = moved ? moved->position : contracts::block_of(config_.spawn({}));
    return contracts::SpawnGuard{center.x, center.z, config_.spawn_protection};
}

void Sessions::permission_update(const Player& player, net::Outbox& out, bool send_level) const {
    const auto level = permission(player);
    if (send_level) out.send(player.id, wire_.entity_event(player.number, static_cast<std::uint8_t>(24 + level)));
    const auto& tree = config_.permission_trees.at(level);
    if (tree && !tree->empty()) return out.send(player.id, tree);
    if (level >= 2 && config_.local_command_tree && !config_.local_command_tree->empty())
        return out.send(player.id, config_.local_command_tree);
    out.send(player.id, wire_.empty_commands());
}

bool Sessions::can_control(net::ConnId sender, std::string_view root) const {
    const auto it = players_.find(sender);
    return it != players_.end() && permission(it->second) >= server::access::required(root);
}

void Sessions::control_reply(net::ConnId recipient, const protocol::nbt::Tag& line, net::Outbox& out) const {
    if (players_.contains(recipient)) out.send(recipient, wire_.system_chat(line));
}

void Sessions::control_feedback(net::ConnId sender, const protocol::nbt::Tag& line, net::Outbox& out) const {
    auto told = echo(sender, out);
    control_reply(sender, line, told);
}

void Sessions::server_feedback(const protocol::nbt::Tag& line, net::Outbox& out) const {
    if (!config_.broadcast_console || !gameplay::game_rule_value(bundle_, game_rules_, "sendCommandFeedback")) return;
    const auto told = out.share(wire_.system_chat(operator_line(Tag::string("Server"), line)));
    for (const auto& [id, player] : players_)
        if (current_roster(player) && permission(player) >= 1) out.send(id, told);
}

void Sessions::console_admin(std::string_view text, net::Outbox& out) {
    if (config_.console_reply) admin_command(nullptr, text, out);
}

void Sessions::admin_command(Player* sender, std::string_view text, net::Outbox& out) {
    if (!config_.access || text.size() > 1024 || command_feedback::illegal_chat_text(text)) return;
    const auto level = sender ? permission(*sender) : std::uint8_t{4};
    const bool modern = bundle_.protocol == 772;
    if (level < required(text.substr(0, text.find(' ')))) {
        if (!sender) return;
        const auto reply = diagnostic(text, {translated("command.unknown.command"), 0}, modern);
        out.send(sender->id, wire_.system_chat(reply.message));
        if (reply.context) out.send(sender->id, wire_.system_chat(*reply.context));
        return;
    }
    std::vector<Subject> subjects;
    std::map<net::ConnId, std::uint8_t> levels;
    for (const auto id : listing_order_) {
        const auto& p = players_.at(id);
        subjects.push_back({p.profile.uuid, p.profile.name, p.remote_address, true});
        levels.emplace(id, permission(p));
    }
    const auto select = [&](std::string_view query) {
        std::vector<Subject> result;
        const auto roster = command_roster(query);
        const auto matches = server::match_player_selector(query, sender ? std::optional{sender->key()} : std::nullopt,
                                                            roster, true, true, {}, selector_scores(query));
        if (matches) for (const auto* match : *matches) {
            const auto& p = players_.at(online_.at({match->key.hi, match->key.lo}));
            result.push_back({p.profile.uuid, p.profile.name, p.remote_address, true});
        }
        return result;
    };
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const Context context{sender ? sender->profile.name : "Server", now, level, config_.op_level, modern,
                          !config_.verified_only, subjects, select};
    const auto result = server::access::run(*config_.access, context, text);
    if (result.permissions_changed) for (const auto& [id, before] : levels) {
        const auto& player = players_.at(id);
        if (before != permission(player)) permission_update(player, out, true);
    }
    const auto rule = [&](std::string_view name) { return gameplay::game_rule_value(bundle_, game_rules_, name) != 0; };
    const auto body_of = [&](const Reply& line) {
        if (line.key != "commands.kick.success" || line.arguments.size() != 2) return feedback(line, modern);
        // The official reply names the player as chat does.
        const auto& name = line.arguments[0];
        const auto player = std::ranges::find_if(players_, [&](const auto& p) { return p.second.profile.name == name; });
        if (player == players_.end()) return feedback(line, modern);
        auto values = Tag::list(TagType::compound);
        values.push(display_name(player->second, modern));
        auto reason = translated("multiplayer.disconnect.kicked");
        if (!line.arguments[1].empty()) {
            reason = Tag::compound();
            reason.set("", Tag::string(line.arguments[1]));
        }
        values.push(std::move(reason));
        return translated(line.key, std::move(values));
    };
    for (const auto& line : result.replies) {
        const bool shared = !line.error && broadcast_reply(line.key);
        if (sender) {
            auto body = body_of(line);
            if (line.error) body = red_line(std::move(body));
            out.send(sender->id, wire_.system_chat(body));
            if (shared && config_.console_reply && rule("logAdminCommands"))
                config_.console_reply(std::format("[{}: {}]", sender->profile.name, console_text(line)));
            continue;
        }
        config_.console_reply(console_text(line));
        if (shared) server_feedback(body_of(line), out);
    }
    std::set<net::ConnId> closing;
    for (const auto player : result.disconnect) {
        const auto it = online_.find(player);
        if (it != online_.end()) closing.insert(it->second);
    }
    if (!result.warning.empty() && config_.console_reply) config_.console_reply(result.warning);
    if (result.recheck_whitelist && config_.enforce_whitelist) {
        for (const auto& [uuid, id] : online_) if (!config_.access->listed(uuid)) closing.insert(id);
    }
    for (const auto id : closing) {
        out.kick(id, result.reason.empty() ? "translate:multiplayer.disconnect.not_whitelisted" : result.reason);
        leave(id, out);
    }
}
} // namespace circuit::view
