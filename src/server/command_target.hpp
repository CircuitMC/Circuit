// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace circuit::server {

// One snapshot of the connected players in the command source's level.
// Pass players in admission order. Names are borrowed for the duration
// of selection. Keys must be unique.
struct CommandPlayer {
    contracts::PlayerKey key;
    std::string_view name;
    contracts::Vec3 position;
    std::int32_t game_mode;
};

// Direct names match ASCII letters without regard to case. The first
// connected player wins a tie. The returned pointer borrows the input.
[[nodiscard]] const CommandPlayer* command_player_named(
    std::string_view name, std::span<const CommandPlayer> players);

// Resolve one player or refuse. An unbounded selector never becomes a
// single target just because only one player happens to be connected.
[[nodiscard]] std::optional<contracts::PlayerKey> select_command_player(
    std::string_view token, contracts::PlayerKey sender, std::span<const CommandPlayer> players);
// Resolve a recipient set for commands which permit multiple players.
// Unbounded groups are returned in roster order. Empty means no delivery.
[[nodiscard]] std::vector<contracts::PlayerKey> select_command_audience(
    std::string_view token, contracts::PlayerKey sender, std::span<const CommandPlayer> players);

} // namespace circuit::server
