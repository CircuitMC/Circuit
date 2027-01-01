// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <cstdint>
#include <limits>
#include <optional>

// Player experience (minecraft.wiki "Experience"; the official servers'
// level, progress and total after every orb a player takes, checked with a
// protocol client on both versions).
namespace circuit::gameplay::experience {

// Queries preserve the signed low 32 bits at extreme levels, including
// negative and zero requirements. Such values are not valid divisors.
constexpr std::int32_t needed(std::int32_t level) noexcept {
    if (level >= 30) return static_cast<std::int32_t>(112u + (static_cast<std::uint32_t>(level) - 30u) * 9u);
    return level >= 15 ? 37 + (level - 15) * 5 : level >= 0 ? 7 + level * 2 : 0;
}

constexpr auto last_point_level = 30 + (std::numeric_limits<std::int32_t>::max() - 112) / 9;

// The two supported protocols return whole points within the current level.
[[nodiscard]] std::optional<std::int32_t> points_at_level(const PlayerInventory& player) noexcept;

// Compute a point grant without touching inventory or consuming an orb.
// Reject a carry past the first unrepresentable level before committing.
struct Balance {
    std::int32_t level{}, total{};
    float progress{};
    std::int32_t points{}; // what the score of the player rises by
    void apply(PlayerInventory& player) const noexcept;
};
[[nodiscard]] std::optional<Balance> after_points(const PlayerInventory* player, std::int32_t points) noexcept;
// Shared by command preflight and the tick owner, including a level
// change that retains fractional progress at its new denominator.
[[nodiscard]] std::optional<Balance> command_balance(const PlayerInventory*, const contracts::ChangeExperience&) noexcept;

// Gives a player experience points: the progress grows by the points over
// what the level needs, in single precision; each whole level carries what
// is left over, rescaled to the next level's need. The total grows too, as
// a 32-bit sum that wraps, and is kept from going below 0. Negative points
// take progress away, and levels while the progress is below 0 (at level 0
// all experience is gone).
void give_points(PlayerInventory& player, std::int32_t points) noexcept;
// Gives (or takes) levels; the total stays. Below level 0 the player has no
// level, progress or total.
void give_levels(PlayerInventory& player, std::int32_t levels) noexcept;
// Sets the progress to `points` of what the level needs (at most one less
// than all of it); the level and total stay.
void set_points(PlayerInventory& player, std::int32_t points) noexcept;

// The level of a gain from `before` to `after` that is the level-up sound's
// occasion (client/xp_death: xp-levelup.js, both versions alike), or 0:
// points reach a multiple of 5 on the way, the first counting; added levels
// must end on one.
constexpr std::int32_t level_reached(std::int32_t before, std::int32_t after, bool by_levels) noexcept {
    if (after <= before) return 0;
    if (by_levels) return after % 5 == 0 ? after : 0;
    const auto next = (static_cast<std::int64_t>(before) / 5 + 1) * 5;
    return next <= after ? static_cast<std::int32_t>(next) : 0;
}

// Earlier replay rules derive an initial seed from the player key.
// In v15 the persisted signed value is authoritative, including zero.
std::int32_t enchantment_seed(const PlayerInventory& player) noexcept;
std::int32_t enchantment_seed(const PlayerInventory& player, const contracts::VersionBundle& bundle) noexcept;

} // namespace circuit::gameplay::experience
