// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "scoreboard.hpp"
#include "command_target.hpp"
#include <functional>
#include <vector>

namespace circuit::protocol { class ContentTables; }

namespace circuit::server {

struct ScoreSource {
    bool allowed{};
    std::string_view player{};
    std::span<const CommandPlayer> online{}; // admission order for direct names
    bool allow_position{true}; // false for a source without a settled selector origin
    std::optional<contracts::Vec3> origin{}; // separate from the actor after execute as or at
    const Scoreboard* scores{}; // optional committed or function-local selector snapshot
    std::optional<contracts::DimensionId> dimension{}; // origin can be in another world than the actor
    // Only an entity-aware host can supply persistent score holders.
    // The names remain valid for the whole parse. Nullopt delegates a
    // player selector while an empty vector never falls back to a player.
    using Holders = std::optional<std::vector<std::string_view>>;
    using Resolver = std::function<Holders(std::string_view, bool multiple)>;
    const Resolver* entities{};
    std::int32_t protocol{769};
};

struct ScoreReply {
    std::int32_t result{};
    // Populated only by the list forms. The caller owns this snapshot.
    std::vector<std::string> names{};
    std::vector<std::pair<std::string, std::int32_t>> scores{};
};

struct ScoreQuery {
    enum Kind { objectives, holders, holder_scores, get, team_list, team_roster } kind{};
    std::string holder{}, objective{};
};

using ScoreRequest = std::variant<contracts::ScoreMutation, ScoreQuery>;

// Admission resolves borrowed names once and owns both operands.
// Query results are sampled from the corresponding committed prefix.
[[nodiscard]] std::expected<ScoreRequest, ScoreError> parse_score_command(std::string_view command, ScoreSource source);
[[nodiscard]] std::expected<ScoreReply, ScoreError> score_query(const Scoreboard& board, const ScoreQuery& request);

// Rows are targets in selector order. Each operation row contains one
// normalized mutation per source. Only its final result counts toward the
// reply. Other writes have one entry per target. Queries remain singular.
struct ScoreWrites {
    std::vector<contracts::ScoreMutation> entries;
    std::size_t sources{1};
};
using ScoreBatch = std::variant<ScoreWrites, ScoreQuery>;
inline constexpr std::size_t max_score_targets = 4096;
[[nodiscard]] std::expected<ScoreBatch, ScoreError> parse_score_batch(std::string_view command, ScoreSource source);
// Preflight a parser-produced expansion against the last published board.
// The caller supplies an upper bound on earlier unpublished mutations.
[[nodiscard]] bool fits_score_group(const Scoreboard& board, const ScoreWrites& group, std::uint64_t pending);
[[nodiscard]] bool valid_score_write(std::string_view command);
[[nodiscard]] bool valid_score_statement(std::string_view command, const protocol::ContentTables* tables = nullptr);
// A nested function needs only the result, never a formatted list.
[[nodiscard]] ScoreResult score_query_result(const Scoreboard& board, const ScoreQuery& query);
[[nodiscard]] std::string_view resolve_score_holder(std::string_view holder, ScoreSource source);

// Complete command text without a leading slash. Only a single literal holder
// or an explicit player source via @s is accepted. No wildcard expansion.
[[nodiscard]] std::expected<ScoreReply, ScoreError> run_score_command(
    Scoreboard& board, std::string_view command, ScoreSource source);
} // namespace circuit::server
