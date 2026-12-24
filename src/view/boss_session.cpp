// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_echo.hpp"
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
        echo(request.sender, out).send(request.sender, wire_.system_chat(reply));
    }
    pending_bar_names_ -= request.audience.size();
    bar_requests_.pop_front();
}
} // namespace circuit::view
