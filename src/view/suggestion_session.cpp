// SPDX-License-Identifier: AGPL-3.0-only
#include "sessions.hpp"
#include "command_feedback.hpp"
#include "command_help.hpp"
#include "../server/access.hpp"
#include "../server/command_target.hpp"
#include "../server/entity_selector.hpp"
#include <algorithm>
#include <set>

namespace circuit::view {
namespace {
// A request that waits keeps its text for as long as the world is frozen.
constexpr std::size_t max_waiting_text = 2048;
using protocol::nbt::Tag;
constexpr std::size_t max_tag_visits = 65536;
} // namespace

std::vector<std::string> Sessions::names_for(const Player& sender, NameList list, std::string_view subject,
                                             const runtime::Engine* engine, NamesRead& read) const {
    std::vector<std::string> names;
    const auto& self = sender.profile.name;
    const auto entries = [&] { return config_.access ? &config_.access->entries() : nullptr; };
    using enum NameList;
    switch (list) {
    case players:
        for (const auto id : listing_order_) names.push_back(players_.at(id).profile.name);
        break;
    case objectives: case triggers: case unprimed: case teams: {
        if (!scores_) break;
        const auto& board = scores_->board();
        if (list == teams) {
            for (const auto& [name, team] : board.teams()) names.push_back(name);
            break;
        }
        const auto holder = subject.empty() || subject == "@s" ? std::string_view(self) : subject;
        for (const auto& [name, objective] : board.objectives()) {
            if (list != objectives && objective.settings.criterion != "trigger") continue;
            if (list == triggers && !board.enabled({self, name})) continue;
            if (list == unprimed && holder != "*" && board.enabled({holder, name})) continue;
            names.push_back(name);
        }
        break;
    }
    case bossbars:
        for (const auto& [id, bar] : bars_.entries()) names.push_back(id);
        break;
    case storages: {
        names = (pending_storage_ ? *pending_storage_ : storage_).names();
        break;
    }
    case sequences:
        read.live = true;
        if (engine) names = engine->sequence_names();
        break;
    case enabled_packs: case available_packs:
        for (auto& name : pack_list(list == enabled_packs))
            names.push_back(name == "vanilla" ? name : "\"" + server::json_escape(name) + "\"");
        break;
    case scheduled:
        read.live = true;
        if (engine) names = engine->scheduled_functions();
        break;
    case entity_tags:
        read.live = true;
        if (engine) names = tags_of(sender, subject, *engine, read.visits);
        break;
    case operators:
        if (const auto* known = entries()) for (const auto& [id, entry] : known->operators) names.push_back(entry.name);
        break;
    case listed:
        if (const auto* known = entries()) for (const auto& [id, name] : known->allowed) names.push_back(name);
        break;
    case unlisted:
        for (const auto id : listing_order_) {
            const auto& profile = players_.at(id).profile;
            const auto* known = entries();
            if (!known || (subject == "op" ? !known->operators.contains(profile.uuid) : !known->allowed.contains(profile.uuid)))
                names.push_back(profile.name);
        }
        break;
    case banned:
        if (const auto* known = entries()) for (const auto& [id, ban] : known->banned) names.push_back(ban.name);
        break;
    case addresses:
        if (const auto* known = entries()) for (const auto& [address, ban] : known->addresses) names.push_back(address);
        break;
    }
    return names;
}

// The command tags of the entities a target names, in ascending order.
std::vector<std::string> Sessions::tags_of(const Player& sender, std::string_view target, const runtime::Engine& engine,
                                           std::size_t& visits) const {
    std::set<std::string> tags;
    const auto collect = [&](std::span<const std::string> values) { tags.insert(values.begin(), values.end()); };
    const auto player = [&](contracts::PlayerKey key) {
        if (const auto body = engine.player(key); body && body->avatar) collect(body->avatar->labels.values());
    };
    const auto roster = command_roster(target);
    if (!target.starts_with('@')) {
        if (const auto* named = server::command_player_named(target, roster)) player(named->key);
    } else {
        std::size_t end{}, budget = max_tag_visits;
        const auto parsed = server::selector::read(target, tables_, end);
        if (!parsed || end != target.size()) return {};
        // Suggestions read no records, so a selector with nbt names nothing.
        const server::selector::World world{tables_, engine, roster, config_.data && config_.data->packs ? &*config_.data->packs : nullptr, selector_scores(target)};
        const auto key = sender.key();
        const auto found = server::selector::match(*parsed, world, sender.dimension, sender.position,
                                                   server::EntityTarget{sender.dimension, {}, {key.hi, key.lo}}, budget);
        visits += max_tag_visits - budget;
        if (!found) return {};
        for (const auto& entry : *found) {
            if (!entry.id.value) player({entry.uuid.high, entry.uuid.low});
            else if (const auto body = engine.entity(entry.dimension, entry.id)) collect(body->tags().values());
        }
    }
    return {tags.begin(), tags.end()};
}

void Sessions::suggest_command(const Player& sender, const CommandHint& request, const runtime::Engine* engine, net::Outbox& out) {
    const auto level = permission(sender);
    const auto& scoped = config_.permission_help.at(level);
    const auto& all = config_.permission_help.back();
    const auto& help = all ? all : scoped ? scoped : config_.command_help;
    if (!help && plain_tree_.empty()) plain_tree_ = recorded_tree(bundle_, {});
    const auto answer = [&](const Suggestions& found) {
        std::vector<std::string_view> matches;
        std::vector<Tag> labels;
        std::vector<const Tag*> tips;
        labels.reserve(found.matches.size());
        for (const auto& match : found.matches) {
            matches.push_back(match.text);
            tips.push_back(match.tooltip.empty() ? nullptr : &labels.emplace_back(command_feedback::translated(match.tooltip)));
        }
        out.send(sender.id, wire_.suggestions(request.transaction, found.start, found.length, matches, tips));
    };
    if (level < 2 && !config_.permission_help[0]) return answer({});
    NamesRead read;
    const SuggestionSource source{bundle_, &tables_, config_.data.get(), [&](NameList list, std::string_view subject) {
        return names_for(sender, list, subject, engine, read);
    }, all && scoped && scoped != all ? std::span<const menu_detail::Node>(scoped->nodes) : std::span<const menu_detail::Node>{}, level >= 2};
    const auto found = suggest(help ? help->nodes : plain_tree_, request.text, source);
    // Known only afterwards: it counts against the later input of this turn.
    if (read.visits) spend_work(clients_.at(sender.id), read.visits, 0);
    const bool pending = !score_requests_.empty() || !bar_requests_.empty() || !storage_requests_.empty() || !placement_requests_.empty();
    // An answer follows the changes that were typed before the question,
    // unless it needs the engine of this moment. Nobody knows when a frozen
    // world makes them, so there it comes at once.
    if (engine && pending && !read.live && (!ticking_.frozen || ticking_.steps)) {
        if (request.text.size() > max_waiting_text || score_requests_.size() >= score_reply_limit) return answer({});
        return read_hud(sender.id, CommandHint(request), out);
    }
    answer(found);
}

void Sessions::complete_command(net::ConnId sender, const server::Wire::Completion& input, const runtime::Engine* engine, net::Outbox& out) {
    suggest_command(players_.at(sender), {input.transaction, input.text}, engine, out);
}
} // namespace circuit::view
