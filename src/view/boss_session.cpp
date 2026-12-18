// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "bossbar.hpp"
#include "command_feedback.hpp"
#include <algorithm>
#include <array>
#include <random>
#include <stdexcept>

namespace circuit::view {
namespace {
using namespace command_feedback;
using Write = contracts::BossMutation;

// Retain the display names captured at authorization only until the
// corresponding command receipt. A frozen backlog must remain bounded.
constexpr std::size_t max_requests = 4096;
constexpr std::size_t max_waiting_names = 8192;

Tag failure(gameplay::BossError error, const Write& input, bool modern) {
    using enum gameplay::BossError;
    switch (error) {
    case duplicate: return protocol::nbt::colored_text("Boss bar already exists", "red");
    case missing: return protocol::nbt::colored_text("Unknown boss bar", "red");
    case unchanged:
        if (std::holds_alternative<Write::Value>(input.write))
            return diagnostic({}, {translated("commands.bossbar.set.value.unchanged")}, modern).message;
        return protocol::nbt::colored_text("Boss bar is unchanged", "red");
    case capacity: return protocol::nbt::colored_text("Boss bar capacity exceeded", "red");
    case invalid_image: case invalid_command: break;
    }
    throw std::logic_error("invalid boss bar outcome");
}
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
    if (!config_.allow_local_commands || score_requests_.size() >= score_reply_limit) return empty();

    std::string_view token = input.text;
    if (token.starts_with('/')) token.remove_prefix(1);
    if (token.starts_with("bossbar set ")) token.remove_prefix(sizeof("bossbar set ") - 1);
    else if (token.starts_with("bossbar remove ")) token.remove_prefix(sizeof("bossbar remove ") - 1);
    else return empty();

    // Only the id arguments ask the server for matches. Never retain an
    // arbitrary client string across a long freeze or expose a pending write.
    if (token.size() > contracts::max_boss_id_bytes ||
        token.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-:/") != token.npos)
        return empty();
    const auto start = static_cast<std::int32_t>(input.text.size() - token.size());
    read_hud(sender, BarCompletion{input.transaction, start, std::string(token)}, out);
}

void Sessions::bar_matches(net::ConnId sender, const BarCompletion& query, net::Outbox& out) const {
    // Resource names are ASCII. Fold the search term but suppress a complete
    // match only when the original input already has the canonical spelling.
    std::array<char, contracts::max_boss_id_bytes> lower;
    std::ranges::transform(query.prefix, lower.begin(), [](char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
    });
    const std::string_view prefix(lower.data(), query.prefix.size());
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
    if (!scores_ || !config_.allow_local_commands || illegal_chat_text(text)) return;
    const bool modern = bundle_.protocol == 772;
    const auto roster = command_roster();
    auto parsed = boss_write(true, bundle_.protocol, text, sender.key(), roster);
    if (!parsed) {
        const auto response = diagnostic(text, parsed.error(), modern);
        out.send(sender.id, wire_.system_chat(response.message));
        if (response.context) out.send(sender.id, wire_.system_chat(*response.context));
        return;
    }
    const auto* audience = std::get_if<Write::Players>(&parsed->write);
    const auto count = audience ? audience->members.size() : 0;
    if (bar_requests_.size() >= max_requests || count > max_waiting_names - pending_bar_names_)
        return score_reply(sender.id, out, "Too many pending boss bar requests", true);

    std::vector<Tag> names;
    if (count) {
        names.reserve(count);
        for (const auto& member : roster) {
            if (!std::ranges::binary_search(audience->members, member.key)) continue;
            const auto id = online_.at({member.key.hi, member.key.lo});
            names.push_back(display_name(players_.at(id), modern));
        }
        if (names.size() != count) throw std::logic_error("incomplete boss bar roster");
    }
    bar_requests_.push_back({commands_.next_admission(), sender.id, *parsed, std::move(names)});
    if (!commands_.admit(std::move(*parsed))) {
        bar_requests_.pop_back();
        return score_reply(sender.id, out, "Cannot admit boss bar command", true);
    }
    pending_bar_names_ += count;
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
            : failure(update.result.error(), update.command, modern);
        out.send(request.sender, wire_.system_chat(reply));
    }
    pending_bar_names_ -= request.audience.size();
    bar_requests_.pop_front();
}
} // namespace circuit::view
