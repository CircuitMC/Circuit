// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "command_error.hpp"
#include "../server/score_command.hpp"
#include <circuit/gameplay/scoreboard.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/nbt.hpp>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

// The replies of /scoreboard, /team and /trigger as official servers word
// them (tests/fixtures/commands/score-*.txt).
namespace circuit::view::score_feedback {
using protocol::nbt::Tag;

struct Names {
    const gameplay::Scoreboard& board;
    std::function<Tag(std::string_view holder)> holder; // how a reply mentions one holder
    bool modern{};
    const protocol::ContentTables* tables{}; // reads selectors in rejected text
};

// Taken before the write is applied: the removed name, or that the write
// changes nothing the caller would hear about.
struct Prior {
    std::optional<Tag> label;
    bool quiet{};
};
[[nodiscard]] Prior prior(const contracts::ScoreMutation&, const Names&);

// `targets` counts holders and `total` sums their results. No reply when an
// objective already had the requested presentation.
[[nodiscard]] std::optional<Tag> success(const contracts::ScoreMutation&, std::size_t targets, std::int32_t total,
                                         bool removing, const Prior&, const Names&);
[[nodiscard]] std::optional<Tag> failure(gameplay::ScoreError, const contracts::ScoreMutation&, const Names&);
[[nodiscard]] std::vector<Tag> answer(const server::ScoreQuery&, const std::expected<server::ScoreReply, gameplay::ScoreError>&,
                                      const Names&);

// Why the text of a rejected command could not be read. Nothing when the
// words are well formed or the fault is one this server adds.
[[nodiscard]] std::optional<command_feedback::CommandError> misread(std::string_view text, const Names&);

// A holder's name with the holder itself on hover.
[[nodiscard]] Tag holder_label(std::string_view holder, Tag name, bool modern);
} // namespace circuit::view::score_feedback
