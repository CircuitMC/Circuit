// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/weather.hpp>
#include <functional>
#include <map>
#include <optional>

namespace circuit::gameplay::detail {
// The next state of a respawn anchor that can still take glowstone.
std::optional<BlockState> charged_anchor(BlockState);
using SpawnPlan = contracts::Result<std::function<void()>>;
std::optional<SpawnPlan> plan_spawn_block(RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState);

enum class WakeReason { manual, morning, interrupted, death };
void leave_bed(RuleContext&, contracts::PlayerKey, PlayerAvatar&, WakeReason);
bool villager_bed(RuleContext&, contracts::EntityId, bool entering);
void tick_sleep(RuleContext&, contracts::PlayerKey, PlayerAvatar&, bool skipped);
bool finish_night(RuleContext&, const std::map<contracts::PlayerKey, Presence>&, Weather&, std::int64_t& day_time);
bool sync_bed_position(RuleContext&, const contracts::CommandBody&, std::map<contracts::PlayerKey, Presence>&);

struct SpawnLanding {
    contracts::Vec3 position;
    float yaw{};
};

// A persistent point may be outside the volume that the player and
// surrounding ticket ring can occupy.
bool can_load_spawn(const contracts::VersionBundle&, const RespawnPoint&) noexcept;

// A bed or charged anchor takes precedence even at a forced point.
bool spawn_uses_neighbors(contracts::DimensionId, BlockState);

// A missing chunk is a retry. An obstructed point uses the fallback.
contracts::Result<std::optional<SpawnLanding>> personal_spawn(RuleContext&, const PlayerAvatar&);
} // namespace circuit::gameplay::detail
