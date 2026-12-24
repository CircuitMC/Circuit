// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "score_wire.hpp"
#include <circuit/gameplay/score_events.hpp>
#include <cstdint>
#include <functional>

namespace circuit::server {

// One committed presentation shared by all viewers. Simulation receipts
// supply the final values, including records that require no live packet.
class ScoreProjection {
public:
    using Deliver = std::function<void(protocol::Bytes)>;
    // Borrow the mutation only while delivering this committed result.
    struct Update {
        std::uint64_t admission;
        const contracts::ScoreMutation& command;
        ScoreResult result;
        std::optional<std::int32_t> source{};
        gameplay::ScoreProfiles profiles{};
    };
    ScoreProjection(std::int32_t protocol, const Scoreboard::Image& image);
    [[nodiscard]] const Scoreboard& board() const noexcept { return board_; }
    [[nodiscard]] std::vector<protocol::Bytes> join() const { return wire_.snapshot(board_); }
    void commit(Update update, const Deliver& deliver);
    void release(entity::Uuid holder, const Deliver& deliver);
    void automatic(const gameplay::ScoreNotice& notice, const Deliver& deliver);

private:
    ScoreWire wire_;
    Scoreboard board_;
    [[nodiscard]] bool shown(std::string_view name) const;
    void set(const contracts::ScoreKey& key, std::int32_t score, const Deliver& deliver, bool silent = false,
             contracts::PlayerKey profile = {});
};
} // namespace circuit::server
