// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/player.hpp>
#include "item_travel.hpp"
#include "player_spawn.hpp"

namespace circuit::gameplay::detail {
// A trip only survives to the landing phase of this tick. The input
// contact, charge and cooldown live in the avatar across saves.
struct PlayerTrip {
    contracts::PlayerKey key;
    contracts::DimensionId destination;
    std::optional<NetherTrip> gate;
    player::Stance pose;
    BlockPos spawn;
    std::optional<BlockPos> personal{};
    std::optional<SpawnLanding> landing{};
};

// Consume last tick's contact before looking at the current body.
// The first exit from the End removes the player until the client
// requests a respawn. It does not create a landing in this tick.
[[nodiscard]] std::optional<PlayerTrip> player_portal_turn(
    RuleContext&, contracts::PlayerKey, PlayerAvatar&, player::Pose, BlockPos spawn);
void request_player_landing(TicketSet&, Tick now, const contracts::RuleLimits&, const PlayerTrip&);
// An obstructed personal return needs a second reservation at world spawn.
[[nodiscard]] bool resolve_player_return(RuleContext&, PlayerTrip&);
[[nodiscard]] Presence land_player(RuleContext&, const PlayerTrip&, float spawn_angle);

// Arrival belongs to the level of the projectile. A cross-level transfer
// closes the old window before moving the presence and resolving damage.
[[nodiscard]] std::optional<contracts::DimensionId> pearl_source(RuleContext&, contracts::PlayerKey, Vec3, EntityId);
void leave_for_pearl(RuleContext&, contracts::PlayerKey);
void arrive_by_pearl(RuleContext&, contracts::PlayerKey, Vec3, EntityId);
} // namespace circuit::gameplay::detail
