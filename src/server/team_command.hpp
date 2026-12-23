// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "score_command.hpp"
#include <circuit/contracts/version.hpp>
#include <optional>
#include <span>

namespace circuit::server {

struct TeamLine {
    contracts::TeamWrite operation{};
    std::string target{};
    bool listing{};
};

// The last argument may be a component spread over multiple tokens.
// Its original source slice must remain contiguous while parsing.
[[nodiscard]] std::optional<TeamLine> parse_team(std::span<const std::string_view> args,
                                                const contracts::VersionBundle&);

// A console source has a roster, but no implicit executor or position.
[[nodiscard]] std::expected<ScoreBatch, ScoreError> roster_team(std::string_view text,
    const contracts::VersionBundle&, std::span<const CommandPlayer> players,
    std::optional<contracts::PlayerKey> actor, const Scoreboard* board);

} // namespace circuit::server
