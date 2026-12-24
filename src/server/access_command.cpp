// SPDX-License-Identifier: AGPL-3.0-only
#include "access_command.hpp"
#include <circuit/auth.hpp>
#include <algorithm>
#include <charconv>

namespace circuit::server::access {
namespace {
std::string lower(std::string_view text) {
    std::string value(text);
    for (auto& c : value) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return value;
}

std::string_view word(std::string_view& text) {
    const auto split = text.find(' ');
    const auto result = text.substr(0, split);
    text = split == text.npos ? std::string_view{} : text.substr(split + 1);
    return result;
}

Outcome failure() { return detail::error("command.unknown.argument"); }
Outcome unavailable() { return detail::error("commands.generic.failed"); }

Outcome policy(Book& book, std::string_view sub) {
    if (sub == "list") {
        const auto& known = book.entries().allowed;
        if (known.empty()) return {{{"commands.whitelist.none"}}};
        std::string names;
        for (const auto& [_, name] : known) {
            if (!names.empty()) names += ", ";
            names += name;
        }
        return {{{"commands.whitelist.list", {std::move(names)}, static_cast<std::int32_t>(known.size())}}};
    }
    if (sub == "reload") {
        if (!book.reload(File::allowed)) return unavailable();
        Outcome result{{{"commands.whitelist.reloaded"}}};
        result.recheck_whitelist = true;
        return result;
    }
    if (sub != "on" && sub != "off") return failure();
    auto next = book.entries();
    const bool enabled = sub == "on";
    if (next.whitelist == enabled)
        return detail::error(enabled ? "commands.whitelist.alreadyOn" : "commands.whitelist.alreadyOff");
    next.whitelist = enabled;
    if (!book.commit(File::settings, std::move(next))) return unavailable();
    Outcome result{{{enabled ? "commands.whitelist.enabled" : "commands.whitelist.disabled"}}};
    result.recheck_whitelist = enabled;
    return result;
}
} // namespace

bool manages(std::string_view root) {
    return root == "op" || root == "deop" || root == "whitelist" || root == "kick" || root == "ban" ||
           root == "ban-ip" || root == "banlist" || root == "pardon" || root == "pardon-ip" ||
           root == "setidletimeout";
}

std::uint8_t required(std::string_view root) {
    if (root == "stop" || root == "save-all" || root == "save-off" || root == "save-on" ||
        root == "perf" || root == "jfr") return 4;
    if (manages(root) || root == "transfer" || root == "tick" || root == "debug") return 3;
    if (root == "list" || root == "help" || root == "me" || root == "msg" || root == "tell" ||
        root == "w" || root == "teammsg" || root == "tm" || root == "trigger" || root == "random") return 0;
    return 2;
}

Outcome detail::error(std::string key) {
    return {{{std::move(key), {}, {}, true}}};
}

std::vector<Subject> detail::subjects(const Lists& lists, const Context& context, std::string_view token) {
    if (token.empty()) return {};
    if (token.starts_with('@')) return context.select ? context.select(token) : std::vector<Subject>{};
    const auto wanted = lower(token);
    const auto id = uuid(token);
    const auto matches = [&](Uuid key, const std::string& name) { return key == id || lower(name) == wanted; };
    for (const auto& player : context.players) if (matches(player.uuid, player.name)) return {player};
    for (const auto& [key, entry] : lists.operators) if (matches(key, entry.name)) return {{key, entry.name}};
    for (const auto& [key, name] : lists.allowed) if (matches(key, name)) return {{key, name}};
    for (const auto& [key, entry] : lists.banned) if (matches(key, entry.name)) return {{key, entry.name}};
    if (!context.offline || !auth::valid_player_name(wanted)) return {};
    const auto generated = uuid(auth::offline_uuid(wanted));
    if (!generated) return {};
    return {{*generated, wanted}};
}

Outcome run(Book& book, const Context& context, std::string_view line) {
    const auto root = word(line);
    if (!manages(root) || context.permission < required(root)) return detail::error("command.unknown.command");
    const auto verb = word(line);
    if (root == "setidletimeout") {
        if (verb.empty() || !line.empty()) return failure();
        std::int32_t minutes{};
        const auto [p, ec] = std::from_chars(verb.begin(), verb.end(), minutes);
        if (ec != std::errc{} || p != verb.end() || minutes < 0) return failure();
        auto next = book.entries();
        next.idle_minutes = minutes;
        if (!book.commit(File::settings, std::move(next))) return unavailable();
        if (!minutes) return {{{"commands.setidletimeout.success.disabled"}}};
        return {{{"commands.setidletimeout.success", {}, minutes}}};
    }
    const bool whitelist = root == "whitelist";
    if (whitelist && verb != "add" && verb != "remove") return line.empty() ? policy(book, verb) : failure();
    if (!whitelist && root != "op" && root != "deop") return detail::sanctions(book, context, root, verb, line);
    const auto target = whitelist ? word(line) : verb;
    if (!line.empty() || target.empty()) return failure();
    const auto subjects = detail::subjects(book.entries(), context, target);
    if (subjects.empty()) return detail::error("argument.player.unknown");
    auto next = book.entries();
    Outcome result;
    const bool add = root == "op" || verb == "add";
    const std::string prefix = whitelist ? "commands.whitelist." + std::string(verb) : "commands." + std::string(root);
    for (const auto& player : subjects) {
        if (whitelist) {
            if (add && !next.allowed.emplace(player.uuid, player.name).second) continue;
            if (!add && !next.allowed.erase(player.uuid)) continue;
        } else {
            if (add && !next.operators.emplace(player.uuid, Operator{player.name, context.op_level, false}).second) continue;
            if (!add && !next.operators.erase(player.uuid)) continue;
        }
        const auto& label = !context.modern && !whitelist ? subjects.front().name : player.name;
        result.replies.push_back({prefix + ".success", {label}});
    }
    if (result.replies.empty()) return detail::error(prefix + ".failed");
    if (!book.commit(whitelist ? File::allowed : File::operators, std::move(next))) return unavailable();
    result.permissions_changed = !whitelist;
    result.recheck_whitelist = !add;
    return result;
}
} // namespace circuit::server::access
