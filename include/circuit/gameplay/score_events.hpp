// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/scoreboard.hpp>
#include <circuit/contracts/statistic_names.hpp>
#include <array>
#include <map>

namespace circuit::gameplay {
class RuleContext;
struct PlayerInventory;

// A value changed during play without a corresponding user admission.
struct ScoreNotice {
    contracts::ScoreKey key;
    std::int32_t value{};
    contracts::PlayerKey profile{};
    bool operator==(const ScoreNotice&) const = default;
};

struct ScoreProfiles {
    contracts::PlayerKey target{}, source{};
    bool operator==(const ScoreProfiles&) const = default;
};

// Retained across frozen command slices, discarded on tick publication.
// Comparisons use avatar state, never a possibly reset scoreboard row.
struct ScoreWatch {
    using Values = std::array<std::int32_t, 6>;
    std::map<contracts::PlayerKey, Values> start{};
    unsigned mask{};
};

namespace score_events {
using Roster = std::map<contracts::PlayerKey, PlayerInventory>;
void begin(RuleContext&);
void finish(RuleContext&);
[[nodiscard]] ScoreProfiles labels(RuleContext&, Scoreboard&, const contracts::ScoreMutation&);
void statistic(RuleContext&, const PlayerInventory&, contracts::StatisticKind, std::string_view key,
               std::int32_t amount, bool reset = false);
void kill(RuleContext&, const PlayerInventory& killer, bool player, std::string_view victim);
}
} // namespace circuit::gameplay
