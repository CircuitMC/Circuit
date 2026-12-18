// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/player.hpp>
#include "item_travel.hpp"

namespace circuit::gameplay::detail {
// A trip only survives to the landing phase of this tick. The input
// contact, charge and cooldown live in the avatar across saves.
struct PlayerTrip {
    contracts::PlayerKey key;
    contracts::DimensionId destination;
    std::optional<NetherTrip> gate;
    std::int32_t pose;
    BlockPos spawn;
};

// Consume last tick's contact before looking at the current body.
// The first exit from the End removes the player until the client
// requests a respawn. It does not create a landing in this tick.
[[nodiscard]] std::optional<PlayerTrip> player_portal_turn(
    RuleContext&, contracts::PlayerKey, PlayerAvatar&, player::Pose, BlockPos spawn);
void request_player_landing(TicketSet&, Tick now, const contracts::RuleLimits&, const PlayerTrip&);
[[nodiscard]] Presence land_player(RuleContext&, const PlayerTrip&, float spawn_angle);
} // namespace circuit::gameplay::detail
