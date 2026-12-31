// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/player.hpp>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace circuit::gameplay {
// Presence is the active, per-level projection of the durable player.
[[nodiscard]] bool valid_avatars(const WorldDump&, bool players, bool travel = false, bool adventure = false,
                                bool locator = false);
[[nodiscard]] bool avatar_input(const contracts::CommandBody&);
namespace detail::boats {
// Whether every vehicle and its riders know of each other.
[[nodiscard]] bool valid_links(const WorldDump&);
// Ends every ride that only the player or only the vehicle knows of, as an
// earlier version could save it. Returns what was done, a line for each.
std::vector<std::string> mend_links(WorldDump&);
} // namespace detail::boats
// Sample pose and equipment at a tick boundary from the same state
// a restore would see. Commands may move a ceiling or swap a helmet.
class AvatarPoses {
public:
    void sample(RuleContext&, contracts::PlayerKey, contracts::Vec3 feet, bool spectator);
    void reset_pose(contracts::PlayerKey);
    void moved(contracts::PlayerKey, player::TickState::Movement);
    void forget(contracts::PlayerKey key) { poses_.erase(key); }
    void guard(contracts::PlayerKey key, std::uint8_t slot) { poses_[key].guard = slot; }
    void disable_guard(contracts::PlayerKey key) {
        if (const auto it = poses_.find(key); it != poses_.end()) it->second.guard.reset();
    }
    void sneak(contracts::PlayerKey key, bool held = true) {
        if (held) poses_[key].pose.sneaking = true;
        else if (const auto it = poses_.find(key); it != poses_.end()) it->second.pose.sneaking = false;
    }
    [[nodiscard]] player::TickState get(contracts::PlayerKey) const;
    // A command moved this player in the running tick. Their client does not
    // know it yet, so what it still says about the old place counts no more.
    void relocated(contracts::PlayerKey key) { relocated_.insert(key); }
    [[nodiscard]] bool stale(contracts::PlayerKey key) const { return relocated_.contains(key); }
private:
    std::set<contracts::PlayerKey> relocated_;
    std::map<contracts::PlayerKey, player::TickState> poses_;
};
// First slot selection in a batch snapshots the item contributing attack
// attributes. Wear and enchantment effects still use the current slot.
using AttackHands = std::map<contracts::PlayerKey, contracts::ItemStack>;
// Run with the source level selected. The caller migrates its presence
// only after the proposed avatar has passed all validation.
[[nodiscard]] bool apply_transport(RuleContext&, const contracts::PlayerTransport&,
                                   contracts::DimensionId destination, AvatarPoses&, AttackHands&);
// The level that a presence elsewhere takes a rider or a sleeper out of.
// depart() runs there, with that level selected, before apply_avatar.
[[nodiscard]] std::optional<contracts::DimensionId> departure(RuleContext&, const contracts::CommandBody&);
void depart(RuleContext&, contracts::PlayerKey);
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
[[nodiscard]] contracts::Result<std::vector<contracts::PlayerKey>> apply_attack_animal(
    RuleContext&, const contracts::PlayerAttackAnimal&, std::uint64_t admission, Ignitions&, const AttackHands&, const AvatarPoses&);
[[nodiscard]] contracts::Result<void> apply_cart_attack(
    RuleContext&, const contracts::PlayerCart&, std::uint64_t admission, const AttackHands&, const AvatarPoses&);
[[nodiscard]] contracts::Result<void> apply_boat_attack(
    RuleContext&, const contracts::PlayerBoat&, std::uint64_t admission, const AttackHands&, const AvatarPoses&);
// Returns true if death or waking changed the active player positions.
bool tick_avatars(RuleContext&, std::map<contracts::PlayerKey, Presence>&, const AvatarPoses&, bool raining, bool skipped = false);
} // namespace circuit::gameplay
