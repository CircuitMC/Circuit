// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include <algorithm>
#include <format>
#include <stdexcept>

namespace circuit::view {
namespace {
using Peer = std::optional<net::ConnId>;

// Bound waiting reads independently. A frozen tick may contain an
// unsupported action before a score request and stay open indefinitely.
constexpr std::size_t max_requests = 4096;
constexpr std::size_t max_reply = 4096;

std::string message(server::ScoreError error) {
    using enum server::ScoreError;
    switch (error) {
    case denied: return "Scoreboard commands are not allowed";
    case syntax: return "Invalid scoreboard command";
    case invalid_name: return "Invalid score holder or objective name";
    case invalid_text: return "Invalid scoreboard display text";
    case duplicate_objective: return "Scoreboard objective already exists";
    case unknown_objective: return "Unknown scoreboard objective";
    case missing_score: return "No score for this holder";
    case invalid_slot: return "Invalid display slot";
    case unchanged_slot: return "Display slot unchanged";
    case division_by_zero: return "Cannot divide by zero";
    case capacity: return "Scoreboard capacity exceeded";
    case invalid_image: break;
    }
    throw std::logic_error("unrecognized scoreboard result");
}
} // namespace

void Sessions::score_reply(Peer target, net::Outbox& out, std::string text, bool error) const {
    if (!target) return config_.console_reply(text);
    if (!players_.contains(*target)) return;
    auto feedback = error ? protocol::nbt::colored_text(std::move(text), "red") : protocol::nbt::text(std::move(text));
    out.send(*target, wire_.system_chat(feedback));
}

void Sessions::score_read(Peer target, net::Outbox& out, const server::ScoreQuery& query) const {
    const auto reply = server::score_query(scores_->board(), query);
    if (!reply) return score_reply(target, out, message(reply.error()), true);
    if (query.kind == server::ScoreQuery::get)
        return score_reply(target, out, std::format("{} has {} [{}]", query.holder, reply->result, query.objective));
    auto text = std::format("{} entries", reply->result);
    const auto append = [&](const std::string& value) {
        if (text.size() + value.size() + 1 > max_reply - 4) {
            text += " ...";
            return false;
        }
        text += ' ';
        text += value;
        return true;
    };
    for (const auto& name : reply->names) if (!append(name)) break;
    for (const auto& [id, value] : reply->scores) if (!append(std::format("{}={}", id, value))) break;
    score_reply(target, out, std::move(text));
}

void Sessions::console_score(std::string_view command, net::Outbox& out) {
    if (!config_.console_reply) return;
    score_command({}, command, out);
}

void Sessions::score_command(Peer sender, std::string_view command, net::Outbox& out) {
    if (!scores_ || (sender && !config_.allow_local_commands))
        return score_reply(sender, out, message(server::ScoreError::denied), true);
    const auto players = command_roster();
    const auto name = sender ? std::string_view(players_.at(*sender).profile.name) : std::string_view{};
    auto request = server::parse_score_command(command, {true, name, players});
    if (!request) return score_reply(sender, out, message(request.error()), true);
    if (score_requests_.size() >= max_requests)
        return score_reply(sender, out, "Too many pending scoreboard requests", true);

    if (auto* query = std::get_if<server::ScoreQuery>(&*request)) {
        if (score_requests_.empty()) return score_read(sender, out, *query);
        score_requests_.push_back({score_requests_.back().admission, sender, std::move(*query)});
        return;
    }
    // Reserve reply ownership before admission. A connection ID includes its
    // generation so a queued report can never reach a later login.
    score_requests_.push_back({commands_.next_admission(), sender, {}});
    if (!commands_.admit(std::move(std::get<contracts::ScoreMutation>(*request)))) {
        score_requests_.pop_back();
        score_reply(sender, out, "Cannot admit scoreboard command", true);
    }
}

void Sessions::score_publish(const runtime::Engine& engine, net::Outbox& out, bool advanced) {
    if (!advanced && (!prefix_ || !prefix_->pending)) return;
    auto updates = advanced ? engine.score_updates() : std::span<const runtime::ScoreUpdate>(prefix_->scores);
    if (prefix_) {
        const auto count = prefix_->scores_sent;
        if (count > updates.size() || (advanced && !std::ranges::equal(updates.first(count), prefix_->scores)))
            throw std::logic_error("score prefix changed after publication");
        updates = updates.subspan(count);
        if (!advanced) prefix_->scores_sent += updates.size();
    }
    auto it = score_requests_.begin();
    std::uint64_t previous{};
    for (const auto& update : updates) {
        if (update.admission <= previous || (it != score_requests_.end() && it->admission < update.admission))
            throw std::logic_error("out-of-order scoreboard receipt");
        previous = update.admission;
        while (it != score_requests_.end() && it->admission == previous) ++it;
    }
    if (advanced && it != score_requests_.end()) throw std::logic_error("missing scoreboard receipt");
    const auto send = [&](const net::Bytes& packet) { broadcast(packet, out); };
    for (const auto& update : updates) {
        scores_->commit({update.admission, update.command, update.result, update.source}, send);
        while (!score_requests_.empty() && score_requests_.front().admission == update.admission) {
            const auto& request = score_requests_.front();
            if (request.query) score_read(request.sender, out, *request.query);
            else if (!update.result) score_reply(request.sender, out, message(update.result.error()), true);
            else score_reply(request.sender, out, std::format("Scoreboard command result {}", *update.result));
            score_requests_.pop_front();
        }
    }
}
} // namespace circuit::view
