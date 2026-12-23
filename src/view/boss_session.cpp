// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_help.hpp"
#include "bossbar.hpp"
#include "command_feedback.hpp"
#include <algorithm>
#include <array>
#include <random>
#include <stdexcept>

namespace circuit::view {
namespace {
using namespace command_feedback;

// Retain the display names captured at authorization only until the
// corresponding command receipt. A frozen backlog must remain bounded.
constexpr std::size_t max_requests = 4096;
constexpr std::size_t max_waiting_names = 8192;
} // namespace

protocol::Uuid Sessions::bar_display(const std::string& key) {
    if (auto found = bar_displays_.find(key); found != bar_displays_.end()) return found->second;
    // These ids live only in the current HUD. Keep all simulation and
    // command random streams independent, including after a world reload.
    if (!bar_domain_) {
        std::random_device source;
        const auto bits = std::uniform_int_distribution<std::uint64_t>{}(source);
        bar_domain_ = (bits & ~std::uint64_t{0xf000}) | 0x4000;
    }
    if (next_bar_ == (std::uint64_t{1} << 62)) throw std::overflow_error("boss bar display ids exhausted");
    const protocol::Uuid id{*bar_domain_, (std::uint64_t{1} << 63) | next_bar_++};
    bar_displays_.emplace(key, id);
    return id;
}

void Sessions::bar_join(const Player& player, net::Outbox& out) {
    for (const auto& [key, bar] : bars_.entries()) {
        if (!bar.shown_to(player.key())) continue;
        const auto packet = boss_join(wire_, bar_display(key), bar, player.key());
        out.send(player.id, packet.value());
    }
}

void Sessions::complete_command(net::ConnId sender, const server::Wire::Completion& input, net::Outbox& out) {
    const auto empty = [&] { out.send(sender, wire_.suggestions(input.transaction, 0, 0, {})); };
    if (permission(players_.at(sender)) < 2 || score_requests_.size() >= score_reply_limit) return empty();

    std::string_view token = input.text;
    if (token.starts_with('/')) token.remove_prefix(1);
    using enum BarCompletion::Domain;
    auto domain = ids;
    const auto ask = [&](BarCompletion::Domain kind, std::string_view tail, std::string_view subject = {}) {
        if (tail.size() > contracts::max_boss_id_bytes || subject.size() > contracts::max_score_name_bytes ||
            tail.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-+#:@[],=!{}") != tail.npos)
            return empty();
        const auto start = static_cast<std::int32_t>(input.text.size() - tail.size());
        read_hud(sender, BarCompletion{input.transaction, start, std::string(tail), kind, std::string(subject)}, out);
    };
    if (config_.command_help && team_commands(*config_.command_help) && token.starts_with("team ")) {
        token.remove_prefix(5);
        const auto split = token.find(' ');
        if (split == token.npos) return empty();
        const auto op = token.substr(0, split);
        token.remove_prefix(split + 1);
        if (op == "leave") return ask(score_holders, token);
        if (op == "join" && token.contains(' ')) return ask(score_holders, token.substr(token.find(' ') + 1));
        if (op == "list" || op == "join" || op == "modify" || op == "remove" || op == "empty")
            return ask(team_names, token);
        return empty();
    }
    if (config_.command_help && criteria_commands(*config_.command_help)) {
        if (token.starts_with("trigger ")) return ask(trigger_names, token.substr(8));
        if (token.starts_with("scoreboard players ")) {
            token.remove_prefix(sizeof("scoreboard players ") - 1);
            const auto split = token.find(' ');
            if (split == token.npos) return empty();
            const auto verb = token.substr(0, split);
            token.remove_prefix(split + 1);
            if (verb == "display") {
                if (token.starts_with("name ")) return ask(score_holders, token.substr(5));
                if (token.starts_with("numberformat ")) return ask(score_holders, token.substr(13));
                return empty();
            }
            if (verb == "enable" && token.contains(' ')) {
                const auto n = token.find(' ');
                return ask(enable_names, token.substr(n + 1), token.substr(0, n));
            }
            if (verb == "operation" && token.contains(' ')) {
                for (int n = 0; n < 3; ++n) {
                    const auto i = token.find(' ');
                    if (i == token.npos || !i) return empty();
                    token.remove_prefix(i + 1);
                }
                return ask(score_holders, token);
            }
            if (verb == "list" || verb == "get" || verb == "set" || verb == "enable" ||
                verb == "reset" || verb == "add" || verb == "remove" || verb == "operation")
                return ask(score_holders, token);
            return empty();
        }
    }
    const bool setting = token.starts_with("bossbar set ");
    const bool getting = token.starts_with("bossbar get ");
    if (setting) token.remove_prefix(sizeof("bossbar set ") - 1);
    else if (getting) token.remove_prefix(sizeof("bossbar get ") - 1);
    else if (token.starts_with("bossbar remove ")) token.remove_prefix(sizeof("bossbar remove ") - 1);
    else return empty();

    // An explicit server request can ask for the next literal, even
    // after an empty or unknown resource id. These fields depend on the verb.
    // Keep the transaction ordered with pending reads.
    if (const auto n = token.find(' '); n != token.npos && (setting || getting)) {
        if (n > contracts::max_boss_id_bytes ||
            token.substr(0, n).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-:/") != token.npos)
            return empty();
        token.remove_prefix(n + 1);
        domain = setting ? set_fields : get_fields;
        if (setting && token.starts_with("players ")) {
            token.remove_prefix(sizeof("players ") - 1);
            domain = recipients;
        }
    }
    // Never retain an arbitrary client string across a long freeze.
    constexpr std::string_view resource = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-:/";
    constexpr std::string_view selector = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-:/@[],=!{} ";
    if (token.size() > contracts::max_boss_id_bytes ||
        token.find_first_not_of(domain == recipients ? selector : resource) != token.npos)
        return empty();
    const auto start = static_cast<std::int32_t>(input.text.size() - token.size());
    read_hud(sender, BarCompletion{input.transaction, start, std::string(token), domain}, out);
}

void Sessions::bar_matches(net::ConnId sender, const BarCompletion& query, net::Outbox& out) const {
    // Resource names are ASCII. Fold the search term but suppress a complete
    // match only when the original input already has the canonical spelling.
    std::array<char, contracts::max_boss_id_bytes> lower;
    std::ranges::transform(query.prefix, lower.begin(), [](char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
    });
    const std::string_view prefix(lower.data(), query.prefix.size());
    using enum BarCompletion::Domain;
    if (query.domain == trigger_names || query.domain == enable_names || query.domain == team_names) {
        const auto& board = scores_->board();
        std::vector<std::string_view> matches;
        const auto accept = [&](std::string_view name) {
            if (name == query.prefix || name.size() < prefix.size()) return;
            const auto fold = [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c); };
            if (std::ranges::equal(prefix, name.substr(0, prefix.size()), {}, fold, fold)) matches.push_back(name);
        };
        if (query.domain == team_names) {
            for (const auto& [key, _] : board.teams()) accept(key);
        } else {
            const auto& self = players_.at(sender).profile.name;
            for (const auto& [key, def] : board.objectives()) {
                if (def.settings.criterion != "trigger") continue;
                if (query.domain == trigger_names ? board.enabled({self, key}) :
                    !board.enabled({query.subject == "@s" ? self : query.subject, key})) accept(key);
            }
        }
        out.send(sender, wire_.suggestions(query.transaction, matches.empty() ? 0 : query.start,
                 matches.empty() ? 0 : static_cast<std::int32_t>(prefix.size()), matches));
        return;
    }
    if (query.domain == recipients || query.domain == score_holders) {
        auto hints = server::player_target_hints(query.prefix);
        auto& matches = hints.options;
        const auto grammar = matches.size();
        if (hints.names) {
            const auto fold = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
            matches.reserve(matches.size() + listing_order_.size());
            for (const auto id : listing_order_) {
                const std::string_view name = players_.at(id).profile.name;
                if (name != query.prefix && name.size() >= prefix.size() &&
                    std::ranges::equal(prefix, name.substr(0, prefix.size()), {}, fold, fold))
                    matches.push_back(name);
            }
            std::ranges::stable_sort(matches, [&](auto a, auto b) {
                return std::ranges::lexicographical_compare(a, b, {}, fold, fold);
            });
        }
        // Labels belong to grammar entries only. Match views into the roster
        // and tooltip pointers remain local to this one serialization.
        std::vector<Tag> labels;
        if (!hints.names) labels.reserve(grammar);
        std::vector<const Tag*> tips(matches.size());
        for (std::size_t i = 0; i < matches.size(); ++i) {
            const auto word = matches[i];
            if (word.size() == 2 && word.front() == '@') {
                constexpr std::string_view codes = "aenprs";
                static const std::array<Tag, 6> selectors{
                    translated("argument.entity.selector.allPlayers"), translated("argument.entity.selector.allEntities"),
                    translated("argument.entity.selector.nearestEntity"), translated("argument.entity.selector.nearestPlayer"),
                    translated("argument.entity.selector.randomPlayer"), translated("argument.entity.selector.self")};
                const auto index = codes.find(word[1]);
                if (index != codes.npos) tips[i] = &selectors[index];
            } else if (!hints.names && word.ends_with('=')) {
                labels.push_back(translated("argument.entity.options." + std::string(word.substr(0, word.size() - 1)) +
                                            ".description"));
                tips[i] = &labels.back();
            }
        }
        const auto offset = static_cast<std::int32_t>(hints.start);
        out.send(sender, wire_.suggestions(query.transaction, matches.empty() ? 0 : query.start + offset,
                                          matches.empty() ? 0 : static_cast<std::int32_t>(prefix.size()) - offset,
                                          matches, tips));
        return;
    }
    if (query.domain != ids) {
        static constexpr std::array<std::string_view, 7> fields{
            "color", "max", "name", "players", "style", "value", "visible"};
        std::array<std::string_view, fields.size()> options;
        std::size_t count{};
        for (auto field : fields) {
            if (query.domain == get_fields && (field == "name" || field == "style" || field == "color")) continue;
            if (field != query.prefix && field.starts_with(prefix)) options[count++] = field;
        }
        const auto length = static_cast<std::int32_t>(prefix.size());
        out.send(sender, wire_.suggestions(query.transaction, count ? query.start : 0, count ? length : 0,
                                           std::span{options}.first(count)));
        return;
    }
    const auto matches = [prefix](std::string_view text) {
        while (!text.starts_with(prefix)) {
            const auto pos = text.find_first_of("_./");
            if (pos == text.npos) return false;
            text.remove_prefix(pos + 1);
        }
        return true;
    };

    // The map is already ordered by canonical id. An unqualified prefix
    // also searches paths in the default namespace.
    std::array<std::string_view, gameplay::BossBars::max_bars> choices;
    std::size_t count{};
    for (const auto& [name, bar] : bars_.entries()) {
        if (query.prefix == name) continue;
        const std::string_view id = name;
        const auto colon = id.find(':');
        if (prefix.contains(':') ? matches(id) :
            matches(id.substr(0, colon)) || (id.starts_with("minecraft:") && matches(id.substr(colon + 1))))
            choices[count++] = id;
    }
    // Accepted tokens and the command prefix are ASCII, so byte offsets
    // and UTF-16 indices agree. The empty response always has range 0..0.
    const auto length = static_cast<std::int32_t>(prefix.size());
    out.send(sender, wire_.suggestions(query.transaction, count ? query.start : 0, count ? length : 0,
                                       std::span{choices}.first(count)));
}

void Sessions::bar_command(const Player& sender, std::string_view text, net::Outbox& out) {
    if (!scores_ || permission(sender) < 2 || illegal_chat_text(text)) return;
    const bool modern = bundle_.protocol == 772;
    const auto reject = [&](const CommandError& error) {
        const auto response = diagnostic(text, error, modern);
        out.send(sender.id, wire_.system_chat(response.message));
        if (response.context) out.send(sender.id, wire_.system_chat(*response.context));
    };
    if (text == "bossbar list" || text.starts_with("bossbar get ")) {
        auto read = boss_read(true, bundle_.protocol, text);
        if (!read) return reject(read.error());
        if (score_requests_.size() >= score_reply_limit)
            return score_reply(sender.id, out, "Too many pending boss bar requests", true);
        return read_hud(sender.id, std::move(*read), out);
    }
    const auto roster = command_roster(text);
    std::vector<contracts::PlayerKey> order;
    auto parsed = boss_write(true, bundle_.protocol, text, sender.key(), roster, selector_scores(text), &order);
    if (!parsed) return reject(parsed.error());
    const auto count = order.size();
    if (bar_requests_.size() >= max_requests || count > max_waiting_names - pending_bar_names_)
        return score_reply(sender.id, out, "Too many pending boss bar requests", true);

    std::vector<Tag> names;
    names.reserve(count);
    for (const auto key : order) {
        const auto id = online_.at({key.hi, key.lo});
        names.push_back(display_name(players_.at(id), modern));
    }
    bar_requests_.push_back({commands_.next_admission(), sender.id, *parsed, std::move(names)});
    if (!commands_.admit(std::move(*parsed))) {
        bar_requests_.pop_back();
        return score_reply(sender.id, out, "Cannot admit boss bar command", true);
    }
    pending_bar_names_ += count;
}

void Sessions::bar_read(net::ConnId sender, const BossRead& query, net::Outbox& out) const {
    const bool modern = bundle_.protocol == 772;
    std::vector<Tag> names;
    if (query.field == BossRead::Field::players) {
        // Membership persists while hidden or offline. Report only members
        // online at this read, without filtering by HUD visibility.
        if (const auto* bar = bars_.find(query.id)) {
            names.reserve(std::min(listing_order_.size(), bar->players.size()));
            for (const auto id : listing_order_) {
                const auto& player = players_.at(id);
                if (std::ranges::binary_search(bar->players, player.key()))
                    names.push_back(display_name(player, modern));
            }
        }
    }
    out.send(sender, wire_.system_chat(boss_query(query, bars_, bars_.order(), modern, names)));
}

void Sessions::bar_commit(const runtime::BossUpdate& update, net::Outbox& out) {
    const auto& key = update.command.id;
    const auto* old = bars_.find(key);
    std::optional<gameplay::BossBar> prior;
    if (old && update.result) prior = *old;
    if (bars_.apply(update.command) != update.result) throw std::logic_error("divergent boss bar projection");
    const auto* current = bars_.find(key);
    if (update.result) {
        const bool tracking = bar_displays_.contains(key);
        const auto online = [&](contracts::PlayerKey p) { return online_.contains({p.hi, p.lo}); };
        if (tracking || (current && current->visible && std::ranges::any_of(current->players, online))) {
            const auto id = bar_display(key);
            for (const auto& delta : boss_changes(wire_, id, prior ? &*prior : nullptr, current)) {
                const auto frame = out.share(delta.packet);
                for (const auto player : delta.recipients) {
                    const auto it = online_.find({player.hi, player.lo});
                    if (it != online_.end()) out.send(it->second, frame);
                }
            }
            if (!current) bar_displays_.erase(key);
        }
    }
    if (bar_requests_.empty() || bar_requests_.front().admission != update.admission) return;
    const auto& request = bar_requests_.front();
    if (players_.contains(request.sender)) {
        const bool modern = bundle_.protocol == 772;
        const auto reply = update.result ? boss_success(update.command, current ? *current : prior.value(), modern,
                                                        request.audience)
            : boss_failure(update.result.error(), update.command, modern);
        out.send(request.sender, wire_.system_chat(reply));
    }
    pending_bar_names_ -= request.audience.size();
    bar_requests_.pop_front();
}
} // namespace circuit::view
