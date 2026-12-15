// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <map>

namespace circuit::gameplay {
// Presence is the active, per-level projection of the durable player.
[[nodiscard]] bool valid_avatars(const WorldDump&, bool players);
[[nodiscard]] bool avatar_input(const contracts::CommandBody&);
[[nodiscard]] contracts::Result<contracts::PlayerPresence> apply_avatar(RuleContext&, const contracts::CommandBody&);
// Apply the same inventory and experience plans on a lethal command
// and on a lethal tick. Caller removes the dead player's presence.
void player_death(RuleContext&, contracts::PlayerKey, const PlayerAvatar&);
// Returns true when a death removed a presence.
bool tick_avatars(RuleContext&, std::map<contracts::PlayerKey, Presence>&);
} // namespace circuit::gameplay
