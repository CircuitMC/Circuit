// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_error.hpp"
#include "command_feedback.hpp"
#include "../server/access_command.hpp"
#include "../server/command_target.hpp"
#include <chrono>
#include <algorithm>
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

std::string console_text(const Reply& reply) {
    const auto& key = reply.key;
    const std::string name = reply.arguments.empty() ? "" : reply.arguments.front();
    if (key == "commands.op.success") return "Made " + name + " a server operator";
    if (key == "commands.deop.success") return "Made " + name + " no longer a server operator";
    if (key == "commands.whitelist.add.success") return "Added " + name + " to the whitelist";
    if (key == "commands.whitelist.remove.success") return "Removed " + name + " from the whitelist";
    if (key == "commands.whitelist.none") return "There are no whitelisted players";
    if (key == "commands.whitelist.list") return std::format("Whitelisted players ({}): {}", reply.count.value(), name);
    if (key == "commands.whitelist.enabled") return "Turned on the whitelist";
    if (key == "commands.whitelist.disabled") return "Turned off the whitelist";
    if (key == "commands.whitelist.reloaded") return "Reloaded the whitelist";
    if (key == "commands.kick.success") return "Kicked " + name + ": " + reply.arguments.at(1);
    if (key == "commands.ban.success" || key == "commands.banip.success")
        return "Banned " + name + ": " + reply.arguments.at(1);
    if (key == "commands.pardon.success" || key == "commands.pardonip.success") return "Unbanned " + name;
    if (key == "commands.banlist.none") return "There are no bans";
    if (key == "commands.banlist.list") return std::format("There are {} bans", reply.count.value());
    if (key == "commands.banlist.entry") return name + " was banned by " + reply.arguments.at(1) + ": " + reply.arguments.at(2);
    if (key == "commands.setidletimeout.success.disabled") return "Disabled the idle timeout";
    if (key == "commands.setidletimeout.success") return std::format("Idle timeout: {} minutes", reply.count.value());
    if (key == "commands.banip.info") return "Affected players: " + name;
    if (key == "argument.player.unknown" || key == "argument.entity.notfound.player") return "No player was found";
    if (key == "commands.generic.failed") return "Could not update the access list";
    if (key.ends_with(".failed") || key.contains(".already")) return "Nothing changed";
    return "Invalid command arguments";
}
} // namespace

std::uint8_t Sessions::permission(const Player& player) const {
    if (config_.allow_local_commands) return 4;
    if (!config_.access || (!player.verified && !config_.local_operators)) return 0;
    return config_.access->level(player.profile.uuid);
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
bool Sessions::spawn_protected(const Player& player, contracts::BlockPos at, const runtime::Engine& engine) const {
    if (!config_.spawn_protection || player.dimension != contracts::DimensionId::overworld || !config_.access ||
        config_.allow_local_commands) return false;
    const auto& operators = config_.access->entries().operators;
    if (operators.empty() || (operators.contains(player.profile.uuid) && (player.verified || config_.local_operators))) return false;
    const auto& moved = engine.globals().world_spawn;
    const auto center = moved ? moved->position : contracts::block_of(config_.spawn({}));
    const auto away = [](std::int64_t a, std::int64_t b) { return a > b ? a - b : b - a; };
    return std::max(away(at.x, center.x), away(at.z, center.z)) <= config_.spawn_protection;
}

    if (players_.contains(recipient)) out.send(recipient, wire_.system_chat(line));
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
    for (const auto& line : result.replies) {
        if (!sender) config_.console_reply(console_text(line));
        else {
            auto body = feedback(line, modern);
            if (line.error) body = red_line(std::move(body));
            out.send(sender->id, wire_.system_chat(body));
        }
    }
    std::set<net::ConnId> closing;
    for (const auto player : result.disconnect) {
        const auto it = online_.find(player);
        if (it != online_.end()) closing.insert(it->second);
    }
    if (result.recheck_whitelist && config_.enforce_whitelist) {
        for (const auto& [uuid, id] : online_) if (!config_.access->listed(uuid)) closing.insert(id);
    }
    for (const auto id : closing) {
        out.kick(id, result.reason.empty() ? "translate:multiplayer.disconnect.not_whitelisted" : result.reason);
        leave(id, out);
    }
}
} // namespace circuit::view
