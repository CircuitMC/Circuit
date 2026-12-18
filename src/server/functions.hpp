// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "calendar.hpp"
#include "score_command.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::data { class DataPacks; }
namespace circuit::runtime { class Engine; }

namespace circuit::server {

std::vector<std::string_view> command_words(std::string_view text);
bool enqueue_placement(std::span<const std::string_view> args, contracts::BlockPos origin,
                       const contracts::VersionBundle& bundle, contracts::CommandQueue& queue,
                       contracts::DimensionId level = contracts::DimensionId::overworld);

struct CommandSource {
    contracts::BlockPos origin;
    const contracts::VersionBundle& bundle;
    std::string_view fingerprint;
    const std::map<std::string, std::int32_t>& rules;
    const runtime::Engine& engine;
    std::int64_t day_time;
    // Next admission at publication of the supplied tick. Absent while
    // publishing a prefix or before the initial snapshot is available.
    std::optional<std::uint64_t> settled;
    bool moving{};
    contracts::DimensionId level{contracts::DimensionId::overworld};
    // Borrow the board and names from this authorized session only for
    // the duration of a call. A staged group can outlive its queue entry.
    const Scoreboard* scores{};
    ScoreSource sender{};
    bool pending_scores{};
    bool score_reply_available{true};
};

struct CommandReport {
    enum class Reply { function, placement, passed, failed, skipped, calendar, score, score_read, group } reply{};
    std::string function;
    std::size_t writes{}, admissions{}, steps{}, skipped{};
    struct Clock {
        std::uint64_t admission{}; // zero for a query
        CalendarResult result;
    };
    std::vector<Clock> clocks;
    // Last score admission in an expanded chain, or zero for none. It
    // orders later reads without requesting one reply per nested command.
    std::uint64_t last_score{};
    // Single-context execute reads use the direct query boundary.
    // Functions and multi-context commands summarize nested reads.
    std::optional<ScoreQuery> query{};
    std::optional<ScoreResult> last_read{};
    std::size_t reads{};
    // Direct execute only. Nested writes share one silent marker.
    std::size_t score_receipts{1}, score_sources{1};
};

class Functions {
public:
    static Functions compile(const contracts::VersionBundle& bundle, const data::DataPacks& packs);
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] std::size_t tag_count() const noexcept;
    [[nodiscard]] std::span<const std::string> notes() const noexcept;

    // Only for an authorized local command. Validate and enqueue the entire
    // call in source order. Actual effects are decided in the tick.
    [[nodiscard]] std::expected<CommandReport, std::string> execute(
        std::string_view command, const CommandSource& source, contracts::CommandQueue& queue) const;

private:
    struct Index;
    std::shared_ptr<const Index> index_;
};

} // namespace circuit::server
