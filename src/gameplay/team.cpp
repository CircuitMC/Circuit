// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/scoreboard.hpp>

namespace circuit::gameplay {
using contracts::TeamWrite;

bool Scoreboard::Team::valid() const noexcept {
    return display.valid() && prefix.valid() && suffix.valid() && color < std::size(contracts::team_colors) &&
           visibility < 4 && deaths < 4 && collision < 4 && members.size() <= max_scores;
}

std::string_view Scoreboard::membership(std::string_view holder) const noexcept {
    const auto it = membership_.find(holder);
    return it == membership_.end() ? std::string_view{} : std::string_view(it->second);
}

bool Scoreboard::leave_team(std::string_view holder) {
    const auto it = membership_.find(holder);
    if (it == membership_.end()) return false;
    teams_.at(it->second).members.erase(it->first);
    membership_.erase(it);
    return true;
}

bool Scoreboard::restore_teams(const Teams& teams) {
    if (teams.size() > max_objectives) return false;
    for (const auto& [name, team] : teams) {
        if (!valid_objective(name) || !team.valid() || team.members.size() > max_scores - membership_.size())
            return false;
        for (const auto& member : team.members)
            if (!valid_holder(member) || !membership_.emplace(member, name).second) return false;
    }
    teams_ = teams;
    return true;
}

ScoreResult Scoreboard::change_team(const TeamWrite& op) {
    using enum TeamWrite::Action;
    const auto unchanged = std::unexpected(ScoreError::unchanged_slot);
    if (op.action == leave) {
        leave_team(op.member);
        return 1;
    }
    auto it = teams_.find(op.team);
    if (op.action == create) {
        if (it != teams_.end()) return std::unexpected(ScoreError::duplicate_objective);
        if (teams_.size() >= max_objectives) return std::unexpected(ScoreError::capacity);
        teams_.emplace(op.team, Team{op.text});
        return static_cast<std::int32_t>(teams_.size());
    }
    if (it == teams_.end()) return std::unexpected(ScoreError::unknown_objective);
    auto& team = it->second;
    if (op.action == join) {
        const auto old = membership(op.member);
        if (old == op.team) return 1;
        if (old.empty() && membership_.size() >= max_scores) return std::unexpected(ScoreError::capacity);
        leave_team(op.member);
        team.members.insert(op.member);
        membership_.emplace(op.member, op.team);
        return 1;
    }
    if (op.action == empty || op.action == remove) {
        const auto count = static_cast<std::int32_t>(team.members.size());
        for (const auto& member : team.members) membership_.erase(member);
        if (op.action == remove) {
            teams_.erase(it);
            return static_cast<std::int32_t>(teams_.size());
        }
        if (!count) return unchanged;
        team.members.clear();
        return count;
    }
    if (op.action == prefix || op.action == suffix) {
        (op.action == prefix ? team.prefix : team.suffix) = op.text;
        return 1;
    }
    const auto set = [&](auto& slot, const auto& value) -> ScoreResult {
        if (slot == value) return unchanged;
        slot = value;
        return 0;
    };
    if (op.action == display) return set(team.display, op.text);
    if (op.action == color) return set(team.color, op.option);
    if (op.action == friendly_fire) return set(team.friendly_fire, op.option != 0);
    if (op.action == see_invisible) return set(team.see_invisible, op.option != 0);
    if (op.action == name_visibility) return set(team.visibility, op.option);
    if (op.action == death_visibility) return set(team.deaths, op.option);
    if (op.action == collision) return set(team.collision, op.option);
    return std::unexpected(ScoreError::syntax);
}
} // namespace circuit::gameplay
