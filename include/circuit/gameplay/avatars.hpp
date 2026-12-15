// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/player.hpp>
#include <map>

namespace circuit::gameplay {
// Presence is the active, per-level projection of the durable player.
[[nodiscard]] bool valid_avatars(const WorldDump&, bool players);
[[nodiscard]] bool avatar_input(const contracts::CommandBody&);
// Rebuild the pose at a tick boundary from the same positions and blocks
// a restore would see. Commands in that tick can then change the ceiling.
class AvatarPoses {
public:
    void sample(RuleContext&, contracts::PlayerKey, contracts::Vec3 feet);
    void forget(contracts::PlayerKey key) { poses_.erase(key); }
    void sneak(contracts::PlayerKey key) { poses_[key].sneaking = true; }
    [[nodiscard]] player::Pose get(contracts::PlayerKey) const;
private:
    std::map<contracts::PlayerKey, player::Pose> poses_;
};
// First slot selection in a batch snapshots the item contributing attack
// attributes. Wear and enchantment effects still use the current slot.
using AttackHands = std::map<contracts::PlayerKey, contracts::ItemStack>;
[[nodiscard]] contracts::Result<contracts::PlayerPresence> apply_avatar(
    RuleContext&, const contracts::CommandBody&, AvatarPoses&, AttackHands&);
// Apply the same inventory and experience plans on a lethal command
// and on a lethal tick. Caller removes the dead player's presence.
void player_death(RuleContext&, contracts::PlayerKey, const PlayerAvatar&);
// Fire aspect starts after this tick's burn, including for a player
// who left in the same batch. A new life cancels the old ignition.
using Ignitions = std::map<contracts::PlayerKey, std::int32_t>;
void apply_ignitions(RuleContext&, const Ignitions&);
// A sweep or reflected damage can remove several presences in one command.
[[nodiscard]] contracts::Result<std::vector<contracts::PlayerKey>> apply_attack(
    RuleContext&, const contracts::PlayerAttack&, std::uint64_t admission, Ignitions&, const AttackHands&);
// Returns true when a death removed a presence.
bool tick_avatars(RuleContext&, std::map<contracts::PlayerKey, Presence>&, const AvatarPoses&, bool raining);
} // namespace circuit::gameplay
