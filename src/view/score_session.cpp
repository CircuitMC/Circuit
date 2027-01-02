// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "../server/entity_selector.hpp"
#include "../server/team_command.hpp"
#include "command_echo.hpp"
#include "command_help.hpp"
#include "data_command.hpp"
#include "player_label.hpp"
#include "score_feedback.hpp"
#include <algorithm>
#include <format>
#include <stdexcept>
#include <type_traits>

namespace circuit::view {
namespace {
using Peer = std::optional<net::ConnId>;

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

bool Sessions::official_scores() const {
    return scores_ && config_.command_help && operation_commands(*config_.command_help);
}

protocol::nbt::Tag Sessions::holder_name(std::string_view holder, const runtime::Engine* engine) const {
    using protocol::nbt::Tag;
    const bool modern = bundle_.protocol == 772;
    auto name = Tag::string(std::string(holder));
    const auto player = std::ranges::find_if(players_, [&](const auto& entry) { return entry.second.profile.name == holder; });
    if (player != players_.end()) name = display_name(player->second, modern);
    else if (const auto id = engine ? server::selector::loose_uuid(holder) : std::nullopt) {
        for (auto level = 0; level < 3; ++level)
            (void)engine->visit_loaded_entities(static_cast<contracts::DimensionId>(level), [&](const gameplay::Entity& body) {
                if (body.uuid != *id) return true;
                if (auto label = data_entity_name(body, tables_)) name = entity_label(&scores_->board(), {body.uuid.high, body.uuid.low}, std::move(*label));
                return false;
            });
    }
    return score_feedback::holder_label(holder, std::move(name), modern);
}

void Sessions::score_read(Peer target, net::Outbox& out, const server::ScoreQuery& query, const runtime::Engine* engine) const {
    const auto reply = server::score_query(scores_->board(), query);
    if (target && official_scores()) {
        const score_feedback::Names names{scores_->board(), [&](auto holder) { return holder_name(holder, engine); },
                                          bundle_.protocol == 772, &tables_};
        const auto lines = score_feedback::answer(query, reply, names);
        if (!lines.empty()) {
            if (!players_.contains(*target)) return;
            auto told = echo(*target, out);
            for (const auto& line : lines) told.send(*target, wire_.system_chat(line));
            return;
        }
    }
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

void Sessions::read_hud(Peer sender, HudQuery query, net::Outbox& out, const runtime::Engine* engine) {
    if (score_requests_.empty() && bar_requests_.empty() && storage_requests_.empty() && placement_requests_.empty())
        return reply_hud(sender, query, out, engine);
    // Attach each reply to the latest global write. Multiple reads at the
    // same admission boundary retain their original receive order.
    const auto prior = std::max({score_requests_.empty() ? 0 : score_requests_.back().admission,
                                 bar_requests_.empty() ? 0 : bar_requests_.back().admission,
                                 storage_requests_.empty() ? 0 : storage_requests_.back().admission,
                                 placement_requests_.empty() ? 0 : placement_requests_.back().admission});
    score_requests_.push_back({prior, sender, std::move(query)});
}

void Sessions::reply_hud(Peer sender, const HudQuery& query, net::Outbox& out, const runtime::Engine* engine) {
    if (const auto* score = std::get_if<server::ScoreQuery>(&query)) return score_read(sender, out, *score, engine);
    if (const auto* read = std::get_if<StorageRead>(&query)) return read_storage(sender, *read, out);
    if (const auto* storage = std::get_if<StorageReply>(&query)) {
        storage_bytes_ -= storage->size();
        if (sender && players_.contains(*sender)) {
            out.send(*sender, storage->message);
            if (!storage->context.empty()) out.send(*sender, storage->context);
        }
        return;
    }
    if (!sender || !players_.contains(*sender)) return;
    if (const auto* read = std::get_if<BossRead>(&query)) return bar_read(*sender, *read, out);
    suggest_command(players_.at(*sender), std::get<CommandHint>(query), nullptr, out);
}

void Sessions::console_score(std::string_view command, net::Outbox& out) {
    if (!config_.console_reply) return;
    score_command({}, command, out);
}

void Sessions::score_command(Peer sender, std::string_view command, net::Outbox& out) {
    if (!scores_ || (sender && permission(players_.at(*sender)) < 2 &&
                     !(config_.access && (command == "trigger" || command.starts_with("trigger ")))))
        return score_reply(sender, out, message(server::ScoreError::denied), true);
    const auto players = command_roster(command);
    const auto name = sender ? std::string_view(players_.at(*sender).profile.name) : std::string_view{};
    const bool team = command.starts_with("team ") || command == "team";
    auto request = team ? server::roster_team(command, bundle_, players,
        sender ? std::optional{players_.at(*sender).key()} : std::nullopt, selector_scores(command)) :
        server::parse_score_batch(command, {true, name, players, true, {}, selector_scores(command),
                                             {}, nullptr, bundle_.protocol});
    if (!request) {
        if (sender && official_scores()) {
            const score_feedback::Names names{scores_->board(), [&](auto holder) { return holder_name(holder, nullptr); },
                                              bundle_.protocol == 772, &tables_};
            if (const auto fault = score_feedback::misread(command, names)) {
                const auto response = command_feedback::diagnostic(command, *fault, bundle_.protocol == 772);
                out.send(*sender, wire_.system_chat(response.message));
                if (response.context) out.send(*sender, wire_.system_chat(*response.context));
                return;
            }
        }
        return score_reply(sender, out, message(request.error()), true);
    }
    if (score_requests_.size() >= score_reply_limit)
        return score_reply(sender, out, "Too many pending scoreboard requests", true);

    if (auto* query = std::get_if<server::ScoreQuery>(&*request))
        return read_hud(sender, std::move(*query), out);
    // Reserve reply ownership before admission. A connection ID includes its
    // generation so a queued report can never reach a later login.
    auto& writes = std::get<server::ScoreWrites>(*request);
    auto& group = writes.entries;
    const auto first = commands_.next_admission();
    if (!first || first > INT64_MAX - group.size() || !commands_.can_admit(group.size()))
        return score_reply(sender, out, "Cannot admit scoreboard command", true);
    // A deferred frozen group may already be outside the queue, so use
    // the admission watermark until its score requests have been resolved.
    const auto unsettled = score_requests_.empty() && !placement_scores_ ? 0 : first - std::min(first, settled_admission_);
    const auto pending = std::max<std::uint64_t>(unsettled, commands_.size());
    if (!server::fits_score_group(scores_->board(), writes, pending))
        return score_reply(sender, out, "Not enough reserved scoreboard capacity", true);

    // The parser owns and validates each operand. Capacity and IDs for
    // every target were checked before reserving this one reply.
    score_requests_.push_back({first + group.size() - 1, sender, {}, false, group.size(), writes.sources,
                               command.starts_with("scoreboard players remove ")});
    for (auto& write : group)
        if (!commands_.admit(std::move(write))) throw std::logic_error("score admission preflight changed");
}

void Sessions::check_releases(std::span<const runtime::ScoreRelease> releases, std::size_t before, std::size_t updates) {
    auto last = before;
    for (const auto& release : releases) {
        if ((release.holder == entity::Uuid{}) != release.change.has_value() ||
            (release.change && !release.change->key.valid()) ||
            release.preceding < last || release.preceding - before > updates)
            throw std::logic_error("out-of-order holder removal");
        last = release.preceding;
    }
}

// Merge the projections by admission before addressing the HUD or
// answering a query issued between two global writes.
void Sessions::publish_hud(const runtime::Engine& engine, net::Outbox& out, bool advanced) {
    if (!advanced && (!prefix_ || !prefix_->pending)) return;
    std::size_t preceding{};
    auto releases = advanced ? engine.score_releases() : std::span<const runtime::ScoreRelease>(prefix_->releases);
    auto scores = advanced ? engine.score_updates() : std::span<const runtime::ScoreUpdate>(prefix_->scores);
    auto bars = advanced ? engine.boss_updates() : std::span<const runtime::BossUpdate>(prefix_->bossbars);
    auto storage = advanced ? engine.storage_updates() : std::span<const runtime::StorageUpdate>(prefix_->storage);
    auto placements = advanced ? engine.placement_updates() : std::span<const runtime::PlacementUpdate>(prefix_->placements);
    if (prefix_) {
        const auto skip = [advanced](auto& updates, const auto& sent, std::size_t count) {
            if (count > updates.size() || (advanced && !std::ranges::equal(updates.first(count), sent)))
                throw std::logic_error("HUD prefix changed after publication");
            updates = updates.subspan(count);
        };
        preceding = prefix_->scores_sent + prefix_->bars_sent + prefix_->storage_sent + prefix_->placements_sent;
        skip(releases, prefix_->releases, prefix_->releases_sent);
        skip(scores, prefix_->scores, prefix_->scores_sent);
        skip(bars, prefix_->bossbars, prefix_->bars_sent);
        skip(storage, prefix_->storage, prefix_->storage_sent);
        skip(placements, prefix_->placements, prefix_->placements_sent);
    }

    check_releases(releases, preceding, scores.size() + bars.size() + storage.size() + placements.size());
    // Validate owners and the complete order before sending the first packet.
    const auto ordered = [&](auto visit) {
        const auto next = [](auto updates, std::size_t index) {
            return index < updates.size() ? updates[index].admission : UINT64_MAX;
        };
        std::size_t i{}, j{}, k{}, l{};
        while (i != scores.size() || j != bars.size() || k != storage.size() || l != placements.size()) {
            const auto first = std::min({next(scores, i), next(bars, j), next(storage, k), next(placements, l)});
            if (i < scores.size() && scores[i].admission == first) visit(scores[i++]);
            else if (j < bars.size() && bars[j].admission == first) visit(bars[j++]);
            else if (k < storage.size() && storage[k].admission == first) visit(storage[k++]);
            else visit(placements[l++]);
        }
    };
    auto score = score_requests_.begin();
    auto bar = bar_requests_.begin();
    auto stored = storage_requests_.begin();
    auto placement = placement_requests_.begin();
    std::uint64_t previous{};
    std::size_t received{};
    ordered([&](const auto& update) {
        const auto id = update.admission;
        if (id <= previous || (score != score_requests_.end() && score->admission < id) ||
            (bar != bar_requests_.end() && bar->admission < id) ||
            (stored != storage_requests_.end() && stored->admission < id) ||
            (placement != placement_requests_.end() && placement->admission < id))
            throw std::logic_error("out-of-order HUD receipt");
        previous = id;
        if (score != score_requests_.end() && score->receipts > 1 && score->admission - id < score->receipts) {
            if (!std::is_same_v<std::remove_cvref_t<decltype(update)>, runtime::ScoreUpdate> ||
                score->admission - id != score->receipts - ++received)
                throw std::logic_error("noncontiguous scoreboard selection");
        }
        if (bar != bar_requests_.end() && bar->admission == id) {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(update)>, runtime::BossUpdate>) {
                if (bar->expected != update.command) throw std::logic_error("wrong boss bar response");
                ++bar;
            } else throw std::logic_error("wrong boss bar admission");
        }
        if (stored != storage_requests_.end() && stored->admission == id) {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(update)>, runtime::StorageUpdate>) {
                if (stored->expected != update.command || !update.result)
                    throw std::logic_error("wrong storage response");
                ++stored;
            } else throw std::logic_error("wrong storage admission");
        }
        const bool owned = placement != placement_requests_.end() && placement->admission == id;
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(update)>, runtime::PlacementUpdate>) {
            const auto& command = update.command;
            if ((owned && placement->expected != command) || !update.result.matches(command))
                throw std::logic_error("wrong placement response");
            if (owned) ++placement;
        } else if (owned) throw std::logic_error("wrong placement admission");
        while (score != score_requests_.end() && score->admission == id) {
            if (!score->query && !std::is_same_v<std::remove_cvref_t<decltype(update)>, runtime::ScoreUpdate>)
                throw std::logic_error("wrong scoreboard admission");
            received = 0;
            ++score;
        }
    });
    if (received) throw std::logic_error("truncated scoreboard selection");
    if (advanced && (score != score_requests_.end() || bar != bar_requests_.end() ||
                     stored != storage_requests_.end() || placement != placement_requests_.end()))
        throw std::logic_error("missing HUD receipt");

    std::uint32_t total{};
    const auto send = [&](const net::Bytes& packet) { broadcast(packet, out); };
    std::size_t released{};
    const auto release = [&] {
        while (released < releases.size() && releases[released].preceding == preceding) {
            const auto& receipt = releases[released++];
            if (receipt.change) scores_->automatic(*receipt.change, send);
            else scores_->release(receipt.holder, send);
        }
    };
    release();
    ordered([&](const auto& update) {
        constexpr bool board = std::is_same_v<std::remove_cvref_t<decltype(update)>, runtime::ScoreUpdate>;
        std::optional<score_feedback::Names> names;
        score_feedback::Prior before;
        if constexpr (board) {
            if (!score_requests_.empty() && score_requests_.front().admission == update.admission &&
                score_requests_.front().sender && !score_requests_.front().silent && official_scores()) {
                names.emplace(scores_->board(), [&](auto holder) { return holder_name(holder, &engine); }, bundle_.protocol == 772);
                before = score_feedback::prior(update.command, *names);
            }
        }
        // True when the caller was told in the official words.
        const auto worded = [&](const ScoreRequest& request, std::int32_t sum, bool passed) {
            if constexpr (board) {
                if (!names || request.query) return false;
                if (!players_.contains(*request.sender)) return true;
                const auto line = passed
                    ? score_feedback::success(update.command, request.receipts / request.sources, sum, request.removing, before, *names)
                    : score_feedback::failure(update.result.error(), update.command, *names);
                if (!line) return passed;
                echo(*request.sender, out).send(*request.sender, wire_.system_chat(*line));
                return true;
            }
            return false;
        };
        if constexpr (board)
            scores_->commit({update.admission, update.command, update.result, update.source, update.profiles}, send);
        else if constexpr (std::is_same_v<std::remove_cvref_t<decltype(update)>, runtime::StorageUpdate>)
            storage_commit(update);
        else if constexpr (std::is_same_v<std::remove_cvref_t<decltype(update)>, runtime::PlacementUpdate>)
        {
            if ((update.command.summon || (update.command.operation && std::holds_alternative<contracts::SummonData>(*update.command.operation))) &&
                update.result.status == gameplay::PlacementStatus::placed && official_scores() &&
                !placement_requests_.empty() && placement_requests_.front().admission == update.admission)
                placement_requests_.front().labels.success = summon_line(engine, update.admission);
            // The reply names the entity as the edit left it.
            const auto* edit = update.command.operation ? std::get_if<contracts::EditEntity>(&*update.command.operation) : nullptr;
            if (edit && update.result.status == gameplay::PlacementStatus::placed && !placement_requests_.empty() &&
                placement_requests_.front().admission == update.admission && !placement_requests_.front().labels.names.empty()) {
                const auto body = engine.entity(edit->target.level, edit->target.id);
                if (auto name = body ? data_entity_name(*body, tables_) : std::nullopt) {
                    auto& label = placement_requests_.front().labels.names.front();
                    label = scores_ ? entity_label(&scores_->board(), {edit->target.high, edit->target.low}, std::move(*name)) : std::move(*name);
                }
            }
            placement_commit(update, out);
            if (const auto* move = update.command.operation ? std::get_if<contracts::MoveActors>(&*update.command.operation) : nullptr;
                move && move->to && !move->level && update.result.status == gameplay::PlacementStatus::placed)
                for (std::size_t i = 0; i < move->targets.size(); ++i)
                    carried_.push_back({{move->targets[i].level, move->targets[i].id},
                                        move->looks.empty() ? std::nullopt : std::optional(move->looks[i])});
            const auto* biomes = update.command.operation ? std::get_if<contracts::FillBiome>(&*update.command.operation) : nullptr;
            if (biomes && update.result.status == gameplay::PlacementStatus::placed) {
                const auto level = static_cast<contracts::DimensionId>(update.result.operation->numbers.at(6));
                const auto low = [](std::int32_t a, std::int32_t b) { return std::min(a, b) >> 4; };
                const auto high = [](std::int32_t a, std::int32_t b) { return std::max(a, b) >> 4; };
                for (auto x = low(biomes->first.x, biomes->last.x); x <= high(biomes->first.x, biomes->last.x); ++x)
                    for (auto z = low(biomes->first.z, biomes->last.z); z <= high(biomes->first.z, biomes->last.z); ++z)
                        view_.columns().send_biomes(engine, {level, {x, z}}, out);
            }
        }
        else bar_commit(update, out);
        if constexpr (board) {
            if (!score_requests_.empty()) {
                const auto& request = score_requests_.front();
                const auto remaining = request.admission - update.admission;
                if (request.receipts > 1 && remaining < request.receipts && remaining % request.sources == 0)
                    total += static_cast<std::uint32_t>(update.result.value_or(0));
            }
        }
        while (!score_requests_.empty() && score_requests_.front().admission == update.admission) {
            const auto& request = score_requests_.front();
            if (request.receipts > 1) {
                if constexpr (board) {
                    const auto* control = std::get_if<contracts::ScoreControl>(&update.command.write);
                    const bool passed = update.result ||
                        (total && control && control->action == contracts::ScoreControl::Action::enable);
                    if (worded(request, static_cast<std::int32_t>(total), passed)) {}
                    else if (passed)
                        score_reply(request.sender, out, std::format("Scoreboard command result {}",
                                                   static_cast<std::int32_t>(total)));
                    else score_reply(request.sender, out, message(update.result.error()), true);
                }
                total = 0;
                score_requests_.pop_front();
                continue;
            }
            if (request.silent) {
                score_requests_.pop_front();
                continue;
            }
            // Immediate boss queries already use the command's outbox. A
            // queued one reaches us after that outbox has gone away.
            if (request.query && request.sender && std::holds_alternative<BossRead>(*request.query)) {
                auto told = echo(*request.sender, out);
                reply_hud(request.sender, *request.query, told, &engine);
            } else if (request.query) reply_hud(request.sender, *request.query, out, &engine);
            else if constexpr (board) {
                if (worded(request, update.result.value_or(0), update.result.has_value())) {}
                else if (!update.result) score_reply(request.sender, out, message(update.result.error()), true);
                else score_reply(request.sender, out, std::format("Scoreboard command result {}", *update.result));
            }
            score_requests_.pop_front();
        }
        ++preceding;
        release();
    });
    if (prefix_ && !advanced) {
        prefix_->releases_sent += released;
        prefix_->scores_sent += scores.size();
        prefix_->bars_sent += bars.size();
        prefix_->storage_sent += storage.size();
        prefix_->placements_sent += placements.size();
    }
}
} // namespace circuit::view
