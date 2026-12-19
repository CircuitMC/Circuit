// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/player.hpp>
#include <map>

namespace circuit::gameplay {
// Presence is the active, per-level projection of the durable player.
[[nodiscard]] bool valid_avatars(const WorldDump&, bool players, bool travel = false, bool adventure = false);
[[nodiscard]] bool avatar_input(const contracts::CommandBody&);
// Sample pose and equipment at a tick boundary from the same state
// a restore would see. Commands may move a ceiling or swap a helmet.
class AvatarPoses {
public:
    void sample(RuleContext&, contracts::PlayerKey, contracts::Vec3 feet, bool spectator);
    void reset_pose(contracts::PlayerKey);
    void moved(contracts::PlayerKey, player::TickState::Movement);
    void forget(contracts::PlayerKey key) { poses_.erase(key); }
    void guard(contracts::PlayerKey key, std::uint8_t slot) { poses_[key].guard = slot; }
    void sneak(contracts::PlayerKey key, bool held = true) {
        if (held) poses_[key].pose.sneaking = true;
        else if (const auto it = poses_.find(key); it != poses_.end()) it->second.pose.sneaking = false;
    }
    [[nodiscard]] player::TickState get(contracts::PlayerKey) const;
private:
    std::map<contracts::PlayerKey, player::TickState> poses_;
};
// First slot selection in a batch snapshots the item contributing attack
// attributes. Wear and enchantment effects still use the current slot.
using AttackHands = std::map<contracts::PlayerKey, contracts::ItemStack>;
[[nodiscard]] contracts::Result<contracts::PlayerPresence> apply_avatar(
    RuleContext&, const contracts::CommandBody&, AvatarPoses&, AttackHands&);
// Apply the same inventory and experience plans on a lethal command
// and on a lethal tick. Caller removes the dead player's presence.
void player_death(RuleContext&, contracts::PlayerKey, PlayerAvatar&);
// Fire aspect starts after this tick's burn, including for a player
// who left in the same batch. A new life cancels the old ignition.
using Ignitions = std::map<contracts::PlayerKey, std::int32_t>;
void apply_ignitions(RuleContext&, const Ignitions&);
// A sweep or reflected damage can remove several presences in one command.
[[nodiscard]] contracts::Result<std::vector<contracts::PlayerKey>> apply_attack(
    RuleContext&, const contracts::PlayerAttack&, std::uint64_t admission, Ignitions&, const AttackHands&);
// Resolve a persistent animal identity at execution time. Read pose and
// equipment from the same tick-boundary snapshots as other player actions.
[[nodiscard]] contracts::Result<void> apply_attack_animal(
    RuleContext&, const contracts::PlayerAttackAnimal&, std::uint64_t admission, const AttackHands&, const AvatarPoses&);
// Returns true if death or waking changed the active player positions.
bool tick_avatars(RuleContext&, std::map<contracts::PlayerKey, Presence>&, const AvatarPoses&, bool raining, bool skipped = false);
} // namespace circuit::gameplay
