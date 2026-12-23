// SPDX-License-Identifier: AGPL-3.0-only
#include "team_command.hpp"
#include "functions.hpp"
#include "command_target.hpp"
#include "entity_target.hpp"
#include "anvil_scores.hpp"
#include "../view/title.hpp"
#include <circuit/protocol/content.hpp>

namespace circuit::server {

std::optional<TeamLine> parse_team(std::span<const std::string_view> args, const contracts::VersionBundle& bundle) {
    using namespace contracts;
    using Action = TeamWrite::Action;
    if (args.size() < 2 || args[0] != "team") return {};
    TeamLine line{};
    auto& op = line.operation;
    const auto fields = args.size();
    const auto verb = args[1];
    if (verb == "list" && (fields == 2 || fields == 3)) {
        if (fields == 3) {
            if (!valid_score_objective(args[2])) return {};
            op.team = args[2];
        }
        line.listing = true;
        return line;
    }
    if (fields < 3) return {};
    if (verb != "leave") {
        if (!valid_score_objective(args[2])) return {};
        op.team = args[2];
    }
    if ((verb == "leave" && fields == 3) || (verb == "join" && fields <= 4)) {
        op.action = verb == "join" ? Action::join : Action::leave;
        line.target = verb == "join" && fields == 3 ? "@s" : args.back();
        if (line.target.starts_with('@')) {
            const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
            if (!valid_player_selector(line.target, true) &&
                (!tables || !validate_entity_target(line.target, *tables, true, true, true))) return {};
        } else if (line.target != "*" && !valid_score_holder(line.target)) return {};
        return line;
    }
    const auto label = [&](std::size_t index) {
        const auto* first = args[index].data();
        const auto* last = args.back().data() + args.back().size();
        const auto value = view::command_component({first, last}, 0, bundle.protocol == 772);
        if (!value) return false;
        const auto title = anvil::score_data::title(*value, true);
        if (!title) return false;
        op.text = *title;
        return true;
    };
    if (verb == "add") {
        op.action = Action::create;
        if (fields == 3) op.text.text = op.team;
        else if (!label(3)) return {};
    } else if (verb == "remove" && fields == 3) op.action = Action::remove;
    else if (verb == "empty" && fields == 3) op.action = Action::empty;
    else if (verb == "modify" && fields >= 5) {
        const auto key = args[3];
        if (key == "displayName" || key == "prefix" || key == "suffix") {
            op.action = key == "displayName" ? Action::display : key == "prefix" ? Action::prefix : Action::suffix;
            if (!label(4)) return {};
        } else {
            if (fields != 5) return {};
            const auto choose = [&](Action action, const auto& names) {
                const auto found = std::ranges::find(names, args[4]);
                if (found == std::end(names)) return false;
                op.action = action;
                op.option = static_cast<std::uint8_t>(found - names);
                return true;
            };
            if (key == "color") {
                if (!choose(Action::color, team_colors)) return {};
            } else if (key == "collisionRule") {
                if (!choose(Action::collision, team_collision)) return {};
            } else if (key == "nametagVisibility" || key == "deathMessageVisibility") {
                if (!choose(key == "nametagVisibility" ? Action::name_visibility : Action::death_visibility,
                            team_visibility)) return {};
            } else if (key == "seeFriendlyInvisibles" || key == "friendlyFire") {
                if (args[4] != "false" && args[4] != "true") return {};
                op.action = key == "friendlyFire" ? Action::friendly_fire : Action::see_invisible;
                op.option = args[4] == "true";
            } else return {};
        }
    } else return {};
    if (!op.valid()) return {};
    return line;
}

std::expected<ScoreBatch, ScoreError> roster_team(std::string_view text, const contracts::VersionBundle& bundle,
    std::span<const CommandPlayer> players, std::optional<contracts::PlayerKey> actor, const Scoreboard* board) {
    if (!bundle.rules || bundle.rules->id != contracts::portal_rules) return std::unexpected(ScoreError::denied);
    const auto args = command_words(text);
    const auto line = parse_team(args, bundle);
    if (!line) return std::unexpected(ScoreError::syntax);
    if (line->listing) {
        const auto& key = line->operation.team;
        return ScoreQuery{key.empty() ? ScoreQuery::team_list : ScoreQuery::team_roster, {}, key};
    }
    ScoreWrites writes;
    const auto append = [&](std::string_view name) {
        auto change = line->operation;
        change.member = name;
        if (!change.valid() || writes.entries.size() >= max_score_targets) return false;
        writes.entries.push_back(contracts::ScoreMutation{std::move(change)});
        return true;
    };
    if (line->target == "*") {
        if (!board || board->holder_count() > max_score_targets) return std::unexpected(ScoreError::capacity);
        for (const auto& member : board->holders())
            if (!append(member)) return std::unexpected(ScoreError::invalid_name);
    } else if (line->target.starts_with('@')) {
        auto group = match_player_selector(line->target, actor, players, true, actor.has_value(), {}, board);
        if (!group) return std::unexpected(ScoreError::syntax);
        for (const auto* player : *group)
            if (!append(player->name)) return std::unexpected(ScoreError::capacity);
    } else if (!append(line->target)) return std::unexpected(ScoreError::invalid_name);
    if (writes.entries.empty()) return std::unexpected(ScoreError::invalid_name);
    return writes;
}
} // namespace circuit::server
