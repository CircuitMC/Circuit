// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "scoreboard.hpp"
#include "command_target.hpp"
#include <vector>

namespace circuit::server {

struct ScoreSource {
    bool allowed{};
    std::string_view player{};
    std::span<const CommandPlayer> online{}; // admission order for direct names
};

struct ScoreReply {
    std::int32_t result{};
    // Populated only by the list forms. The caller owns this snapshot.
    std::vector<std::string> names{};
    std::vector<std::pair<std::string, std::int32_t>> scores{};
};

struct ScoreQuery {
    enum Kind { objectives, holders, holder_scores, get } kind{};
    std::string holder{}, objective{};
};

using ScoreRequest = std::variant<contracts::ScoreMutation, ScoreQuery>;

// Admission resolves borrowed names once and owns both operands.
// Query results are sampled from the corresponding committed prefix.
[[nodiscard]] std::expected<ScoreRequest, ScoreError> parse_score_command(std::string_view command, ScoreSource source);
[[nodiscard]] std::expected<ScoreReply, ScoreError> score_query(const Scoreboard& board, const ScoreQuery& request);

// Complete command text without a leading slash. Only a single literal holder
// or an explicit player source via @s is accepted. No wildcard expansion.
[[nodiscard]] std::expected<ScoreReply, ScoreError> run_score_command(
    Scoreboard& board, std::string_view command, ScoreSource source);
} // namespace circuit::server
