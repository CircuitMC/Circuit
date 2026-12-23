// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/experience.hpp>
#include <circuit/gameplay/rng.hpp>
#include <algorithm>
#include <climits>
#include <cmath>

namespace circuit::gameplay::experience {

std::optional<std::int32_t> points_at_level(const PlayerInventory& player) noexcept {
    if (player.xp_level < 0 || !(player.xp_progress >= 0 && player.xp_progress <= 1)) return std::nullopt;
    const float scaled = player.xp_progress * static_cast<float>(needed(player.xp_level));
    // A valid progress of 1 can round INT_MAX to 2^31 in single precision.
    if (scaled >= static_cast<float>(INT_MAX)) return INT_MAX;
    return static_cast<std::int32_t>(std::floor(scaled));
}

void Balance::apply(PlayerInventory& player) const noexcept {
    player.xp_level = level;
    player.xp_total = total;
    player.xp_progress = progress;
}

std::optional<Balance> after_points(const PlayerInventory* player, std::int32_t points) noexcept {
    Balance next{};
    if (player) next = {player->xp_level, player->xp_total, player->xp_progress};
    auto& [level, total, progress] = next;
    if (level < 0 || level > last_point_level || !(progress >= 0 && progress <= 1)) return std::nullopt;
    progress += static_cast<float>(points) / static_cast<float>(needed(level));
    // The total wraps as a 32-bit sum before it is kept from going below 0
    // (both official servers: a total of 30 given the largest int has 0).
    total = std::max(0, static_cast<std::int32_t>(static_cast<std::uint32_t>(total) + static_cast<std::uint32_t>(points)));
    while (progress < 0.0f) {
        if (level == 0) return Balance{};
        const float points_short = progress * static_cast<float>(needed(level));
        --level;
        progress = 1.0f + points_short / static_cast<float>(needed(level));
    }
    while (progress >= 1.0f) {
        if (level == last_point_level) return std::nullopt;
        progress = (progress - 1.0f) * static_cast<float>(needed(level));
        ++level;
        progress /= static_cast<float>(needed(level));
    }
    return next;
}

void give_points(PlayerInventory& player, std::int32_t points) noexcept {
    if (const auto next = after_points(&player, points)) next->apply(player);
}

namespace {
void adjust_levels(Balance& next, std::int32_t levels) noexcept {
    const auto sum = std::int64_t{next.level} + levels;
    if (sum < 0) next = {};
    else next.level = static_cast<std::int32_t>(std::min<std::int64_t>(sum, INT_MAX));
}

float progress_at(std::int32_t level, std::int32_t points) noexcept {
    const auto need = static_cast<float>(needed(level));
    return std::clamp(static_cast<float>(points) / need, 0.0f, (need - 1.0f) / need);
}
} // namespace

std::optional<Balance> command_balance(const PlayerInventory* player, const contracts::ChangeExperience& c) noexcept {
    if (c.set && c.amount < 0) return {};
    if (!c.levels && !c.set) return after_points(player, c.amount);
    Balance next{};
    if (player) next = {player->xp_level, player->xp_total, player->xp_progress};
    if (c.levels && c.set) next.level = c.amount;
    else if (c.levels) adjust_levels(next, c.amount);
    else {
        if (next.level > last_point_level || c.amount >= needed(next.level)) return {};
        next.progress = progress_at(next.level, c.amount);
    }
    return next;
}

void give_levels(PlayerInventory& player, std::int32_t levels) noexcept {
    Balance next{player.xp_level, player.xp_total, player.xp_progress};
    adjust_levels(next, levels);
    next.apply(player);
}

void set_points(PlayerInventory& player, std::int32_t points) noexcept {
    if (player.xp_level < 0 || player.xp_level > last_point_level) return;
    player.xp_progress = progress_at(player.xp_level, points);
}

std::int32_t enchantment_seed(const PlayerInventory& player) noexcept {
    if (player.xp_seed != 0) return player.xp_seed;
    return static_cast<std::int32_t>(static_cast<std::uint32_t>(Rng::derive({player.player.hi, player.player.lo, 0x5850534545440000ULL}).next()));
}

std::int32_t enchantment_seed(const PlayerInventory& player, const contracts::VersionBundle& bundle) noexcept {
    if (bundle.rules && bundle.rules->id == contracts::portal_rules) return player.xp_seed;
    return enchantment_seed(player);
}

} // namespace circuit::gameplay::experience
