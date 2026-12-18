// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstdint>
#include <expected>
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
    bool positioned{true}; // no outstanding movement or position correction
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

// Check syntax independently of the current roster. For name-based
// commands, return borrowed spellings in roster order. Console commands
// have no sender and cannot use a self or location-dependent selector.
[[nodiscard]] bool valid_player_selector(std::string_view token, bool multiple);
[[nodiscard]] std::vector<std::string_view> select_player_names(
    std::string_view token, std::string_view sender, std::span<const CommandPlayer> players,
    bool multiple, bool allow_position = true, std::optional<contracts::Vec3> origin = {});

// A successful null pointer is an empty selector. A missing literal name
// or an unavailable spatial reference is an error, even under 'unless'.
// Only the existence check accepts an unbounded group; it does not fork.
// The returned player borrows the roster.
[[nodiscard]] bool valid_execution_target(std::string_view token, bool existence);
[[nodiscard]] std::expected<const CommandPlayer*, std::string_view> execution_player(
    std::string_view token, std::string_view actor, std::span<const CommandPlayer> players,
    bool existence, bool allow_position, std::optional<contracts::Vec3> origin);

} // namespace circuit::server
