// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "scoreboard.hpp"
#include <circuit/protocol/codec.hpp>

namespace circuit::server {

// Owned play packets, including the packet ID and without network framing.
class ScoreWire {
public:
    explicit ScoreWire(std::int32_t protocol);
    [[nodiscard]] protocol::Bytes team(std::string_view, const Scoreboard::Team&, bool update,
                                       std::span<const std::string_view> members = {}) const;
    [[nodiscard]] protocol::Bytes remove_team(std::string_view) const;
    [[nodiscard]] protocol::Bytes members(std::string_view, std::span<const std::string_view>, bool joining) const;
    [[nodiscard]] protocol::Bytes objective(const Scoreboard& board, std::string_view name, bool update = false) const;
    [[nodiscard]] protocol::Bytes remove(std::string_view name) const;
    [[nodiscard]] protocol::Bytes display(std::size_t slot, std::optional<std::string_view> name) const;
    [[nodiscard]] protocol::Bytes score(ScoreRef ref, std::int32_t value,
                                        const Scoreboard* board = nullptr) const;
    [[nodiscard]] protocol::Bytes reset(std::string_view holder, std::optional<std::string_view> name) const;
    [[nodiscard]] std::vector<protocol::Bytes> snapshot(const Scoreboard& board) const;

private:
    std::int32_t objective_, display_, score_, reset_, team_;
    bool modern_{};
};
} // namespace circuit::server
