// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/stance.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay { class Scoreboard; struct Entity; }

namespace circuit::server {
struct RecipeBook;
struct PlayerBook;

// Shared by command conditions and selector ranges. Both bounds are
// inclusive. The optional is empty for malformed or reversed input.
struct IntegerRange {
    std::int32_t low{INT32_MIN}, high{INT32_MAX};
    [[nodiscard]] bool contains(std::int32_t value) const { return low <= value && value <= high; }
    [[nodiscard]] static std::optional<IntegerRange> parse(std::string_view text);
};

// One snapshot of the connected players in the command source's level.
// Pass players in admission order. Names are borrowed for the duration
// of selection. Keys must be unique.
struct CommandPlayer {
    contracts::PlayerKey key;
    std::string_view name;
    contracts::Vec3 position;
    std::int32_t game_mode;
    bool positioned{true}; // no outstanding movement or position correction
    float yaw{}, pitch{};
    std::optional<gameplay::player::Stance> pose{0}; // absent when the body is not yet available
    std::optional<std::int32_t> xp_level{}; // last published level, absent while unresolved
    contracts::DimensionId dimension{contracts::DimensionId::overworld};
    bool adventure{}; // the command source's rules allow adventure selectors
    const RecipeBook* advancement_data{};
    const PlayerBook* advancements{};
    bool sneaking{};
    std::uint8_t keys{}; // held down: forward, backward, left, right, jump, sneak, sprint from bit 0
};

// Client hints cover syntax only. Spelling strings have static lifetime.
// Offsets are relative to the beginning of the token, in UTF-8 bytes.
struct PlayerTargetHints {
    std::size_t start{};
    bool names{};
    std::vector<std::string_view> options;
};
[[nodiscard]] PlayerTargetHints player_target_hints(std::string_view token);

// The size of the selector or name at the start of a command's remaining
// text, or npos when its option list has no end. Options may contain
// spaces, quoted text and nested lists.
[[nodiscard]] std::size_t player_target_size(std::string_view text);
// The same selector without the optional spaces around its options.
[[nodiscard]] std::string compact_player_target(std::string_view token);

// A recognized parsing failure has a translated key and a precise cursor.
// Other failures retain their command's generic diagnostic.
struct PlayerTargetError {
    std::size_t offset{};
    std::string_view reason;
};
[[nodiscard]] std::optional<PlayerTargetError> player_selector_error(std::string_view token);

// A persistent membership change can require settled coordinates. Legacy
// callers keep their existing selection rules for pending movement.
enum class SelectorReadiness { current, settled };

// Match a selector against one admission-ordered roster. Pointers borrow
// that roster. A successful empty set is distinct from invalid input.
// The actor is the authenticated key, or absent for the console.
// An execution origin changes the anchor without changing the actor.
// A score filter requires a stable board for the duration of selection.
// A missing player's score never behaves like a stored zero.
[[nodiscard]] std::expected<std::vector<const CommandPlayer*>, std::string_view> match_player_selector(
    std::string_view token, std::optional<contracts::PlayerKey> actor, std::span<const CommandPlayer> players,
    bool multiple, bool allow_position = true, std::optional<contracts::Vec3> origin = {},
    const gameplay::Scoreboard* scores = nullptr, SelectorReadiness readiness = SelectorReadiness::current,
    std::optional<contracts::DimensionId> dimension = {});

// Direct names match ASCII letters without regard to case. The first
// connected player wins a tie. The returned pointer borrows the input.
[[nodiscard]] const CommandPlayer* command_player_named(
    std::string_view name, std::span<const CommandPlayer> players);

// Resolve one player or refuse. An unbounded selector never becomes a
// single target just because only one player happens to be connected.
[[nodiscard]] std::optional<contracts::PlayerKey> select_command_player(
    std::string_view token, contracts::PlayerKey sender, std::span<const CommandPlayer> players,
    const gameplay::Scoreboard* scores = nullptr);
// Resolve a recipient set for commands which permit multiple players.
// Unsorted groups retain roster order. Empty means no delivery.
[[nodiscard]] std::vector<contracts::PlayerKey> select_command_audience(
    std::string_view token, contracts::PlayerKey sender, std::span<const CommandPlayer> players,
    const gameplay::Scoreboard* scores = nullptr);

// Check syntax independently of the current roster. For name-based
// commands, return borrowed spellings in selector order. Console commands
// have no sender and cannot use a self or location-dependent selector.
[[nodiscard]] bool valid_player_selector(std::string_view token, bool multiple);
[[nodiscard]] std::vector<std::string_view> select_player_names(
    std::string_view token, std::string_view sender, std::span<const CommandPlayer> players,
    bool multiple, bool allow_position = true, std::optional<contracts::Vec3> origin = {},
    const gameplay::Scoreboard* scores = nullptr, std::optional<contracts::DimensionId> dimension = {});

// A successful null pointer is an empty selector. A missing literal name
// or an unavailable spatial reference is an error, even under 'unless'.
// Only the existence check accepts an unbounded group; it does not fork.
// The returned player borrows the roster.
[[nodiscard]] bool valid_execution_target(std::string_view token, bool existence);
[[nodiscard]] std::expected<const CommandPlayer*, std::string_view> execution_player(
    std::string_view token, std::string_view actor, std::span<const CommandPlayer> players,
    bool existence, bool allow_position, std::optional<contracts::Vec3> origin,
    const gameplay::Scoreboard* scores = nullptr, std::optional<contracts::DimensionId> dimension = {});

// The English name of an entity, for hosts without language data. Unknown for
// composite names and for kinds that only the language data can name.
[[nodiscard]] std::optional<std::string> actor_name(const gameplay::Entity&);
} // namespace circuit::server
