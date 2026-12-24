// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/bossbar.hpp>
#include <circuit/gameplay/scoreboard.hpp>
#include <circuit/protocol/nbt.hpp>
#include <expected>
#include <optional>

namespace circuit::server::anvil::score_data {

using protocol::nbt::Tag;

[[nodiscard]] std::optional<contracts::BossTitle> title(const Tag&, bool modern);
[[nodiscard]] Tag component(const contracts::BossTitle&, bool modern);
[[nodiscard]] std::expected<gameplay::BossSnapshot, std::string> read_bars(const Tag&, bool modern);
[[nodiscard]] Tag write_bars(const gameplay::BossBars::Image&, bool modern);
[[nodiscard]] std::expected<gameplay::ScoreSnapshot, std::string> read_board(const Tag& data, bool modern);
[[nodiscard]] Tag write_board(const gameplay::Scoreboard::Image&, bool modern);

} // namespace circuit::server::anvil::score_data
