// SPDX-License-Identifier: AGPL-3.0-only
#include "access_command.hpp"
#include <algorithm>

namespace circuit::server::access::detail {
namespace {
Outcome list(const Lists& lists, std::string_view target, Time now) {
    if (!target.empty() && target != "players" && target != "ips") return error("command.unknown.argument");
    Outcome result;
    const auto collect = [&](const auto& entries) {
        for (const auto& [_, ban] : entries) {
            if (!ban.active(now)) continue;
            result.replies.push_back({"commands.banlist.entry", {ban.name, ban.source, ban.reason}});
        }
    };
    if (target != "ips") collect(lists.banned);
    if (target != "players") collect(lists.addresses);
    if (result.replies.empty()) return {{{"commands.banlist.none"}}};
    const auto count = static_cast<std::int32_t>(result.replies.size());
    result.replies.insert(result.replies.begin(), Reply{"commands.banlist.list", {}, count});
    return result;
}

Outcome network(Book& book, const Context& context, bool ban, std::string_view token, std::string_view reason) {
    auto ip = address(token);
    if (!ip && ban) {
        for (const auto& player : context.players) {
            if (player.connected && player.name == token) {
                ip = address(player.ip);
                break;
            }
        }
    }
    if (!ip) return error(ban ? "commands.banip.invalid" : "commands.pardonip.invalid");
    auto next = book.entries();
    const auto it = next.addresses.find(*ip);
    const bool active = it != next.addresses.end() && it->second.active(context.now);
    if (active == ban) return error(ban ? "commands.banip.failed" : "commands.pardonip.failed");
    if (ban) next.addresses[*ip] = Ban{*ip, context.source, std::string(reason), context.now, {}};
    else next.addresses.erase(it);
    if (!book.commit(File::addresses, std::move(next))) return error("commands.generic.failed");
    if (!ban) return {{{"commands.pardonip.success", {*ip}}}};
    Outcome result{{{"commands.banip.success", {*ip, std::string(reason)}}}};
    result.reason = "translate:multiplayer.disconnect.ip_banned";
    std::string affected;
    for (const auto& player : context.players) {
        if (!player.connected || address(player.ip) != ip) continue;
        if (!affected.empty()) affected += ", ";
        affected += player.name;
        result.disconnect.push_back(player.uuid);
    }
    if (!result.disconnect.empty())
        result.replies.push_back({"commands.banip.info", {std::move(affected)},
                                  static_cast<std::int32_t>(result.disconnect.size())});
    return result;
}
} // namespace

Outcome sanctions(Book& book, const Context& context, std::string_view verb, std::string_view target,
                  std::string_view tail) {
    if ((verb == "pardon-ip" || verb == "pardon" || verb == "banlist") && !tail.empty())
        return error("command.unknown.argument");
    if (verb == "banlist") return list(book.entries(), target, context.now);
    if (target.empty()) return error("command.unknown.command");
    const auto reason = tail.empty() ? std::string_view("Banned by an operator.") : tail;
    if (verb == "ban-ip" || verb == "pardon-ip") return network(book, context, verb == "ban-ip", target, reason);
    const auto targets = subjects(book, context, target, verb == "pardon" ? std::optional{File::banned} : std::nullopt);
    if (targets.empty()) return error("argument.player.unknown");
    Outcome result;
    if (verb == "kick") {
        result.reason = tail.empty() ? "translate:multiplayer.disconnect.kicked" : "text:" + std::string(tail);
        for (const auto& player : targets) {
            if (!player.connected) continue;
            result.disconnect.push_back(player.uuid);
            result.replies.push_back({"commands.kick.success",
                {player.name, tail.empty() ? "Kicked by an operator." : std::string(tail)}});
        }
        if (result.disconnect.empty()) return error("argument.entity.notfound.player");
        return result;
    }
    const bool ban = verb == "ban";
    auto next = book.entries();
    for (const auto& player : targets) {
        const auto it = next.banned.find(player.uuid);
        const bool active = it != next.banned.end() && it->second.active(context.now);
        if (ban == active) continue;
        if (ban) {
            next.banned[player.uuid] = Ban{player.name, context.source, std::string(reason), context.now, {}};
            if (player.connected) result.disconnect.push_back(player.uuid);
            result.replies.push_back({"commands.ban.success", {player.name, std::string(reason)}});
        } else {
            next.banned.erase(it);
            result.replies.push_back({"commands.pardon.success", {player.name}});
        }
    }
    if (result.replies.empty()) return error(ban ? "commands.ban.failed" : "commands.pardon.failed");
    if (!book.commit(File::banned, std::move(next))) return error("commands.generic.failed");
    result.reason = "translate:multiplayer.disconnect.banned";
    return result;
}
} // namespace circuit::server::access::detail
