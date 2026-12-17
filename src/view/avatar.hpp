// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/player.hpp>
#include <bitset>
#include <map>
#include <memory>
#include <set>
#include <circuit/net/link.hpp>

namespace circuit::view {

// Per connection. The simulation owns durable state. This remembers only
// the last presentation, controls held across input batches and uses
// awaiting their command verdict.
struct AvatarView {
    static AvatarView& of(std::shared_ptr<AvatarView>& view) {
        if (!view) view = std::make_shared<AvatarView>();
        return *view;
    }
    struct Use {
        contracts::ItemStack stack;
        std::uint8_t slot;
        std::int32_t ticks, left;
        bool shield, with_components{};
        std::optional<std::uint64_t> admission{};
    };
    std::vector<contracts::PlayerEffect> effect_commands;
    std::vector<protocol::Bytes> effect_feedback, kill_feedback, beacon_sounds;
    std::optional<Use> use;
    std::optional<contracts::Vec3> spawn;
    std::optional<contracts::Tick> swing;
    std::optional<std::uint8_t> released;
    std::optional<std::uint64_t> attack_admission;
    std::map<std::uint64_t, std::vector<std::uint8_t>> swings;
    std::optional<std::size_t> effects_before_attack;
    std::vector<protocol::Bytes> after_attack;
    bool lifted{}, burning{}, sneak_submitted{};
    [[nodiscard]] bool needs_sneak(bool sneaking, bool spectator) const {
        return sneaking && !spectator && !sneak_submitted && !respawning && previous && !previous->living.dead;
    }
    std::optional<float> completion_health;
    std::optional<protocol::Bytes> respawn_attributes;
    std::int32_t forced_pose{};
    double impact_y{-0.0784};
    std::vector<std::pair<std::uint8_t, server::WireStack>> changed_equipment, pending_wear;
    bool swapped{};
    struct TickEvents {
        std::vector<std::uint64_t> injuries;
        std::bitset<contracts::player_slots> placed;
        bool attacked{}, lethal{}, wear{}, emptied{}, hand_swap{}, sprint_hit{}, relocated{};
    } events;
    bool returning{}, hold_health{}, pending_death{};
    std::uint8_t dead_ticks{}, worn_slots{};
    std::int32_t charge{};
    std::int32_t shield_wait{}, fruit_wait{};
    bool flying{};
    struct Flight {
        // Applied client moves between simulation publications.
        std::optional<contracts::Vec3> last;
        std::optional<contracts::Tick> grounded_teleport;
        std::uint64_t ignore_before{};
        bool hovering{};
        std::uint8_t ticks{};
    } flight;
    bool played_use{}, respawning{};
    std::optional<std::pair<contracts::Vec3, contracts::Vec3>> fruit;
    std::optional<contracts::Vec3> fruit_origin;
    std::vector<gameplay::attributes::Instance> changed, next_attributes;
    // Respawn metadata follows the position and command tree. Environmental
    // impacts publish their velocity with the following metadata update.
    std::vector<protocol::Bytes> respawn_data;
    bool repeat_particles{}, hurt_velocity{}, next_velocity{}, fresh{}, new_body{};
    contracts::Vec3 told_velocity{};
    std::optional<contracts::Vec3> impulse;
    std::set<net::ConnId> observed;
    std::set<gameplay::attributes::Attribute> known;
    std::optional<gameplay::PlayerAvatar> previous;
    gameplay::player::Attributes attributes{};
    std::array<contracts::ItemStack, gameplay::equipment::slot_count> equipment{};
    server::Wire::PlayerData data{};
};

} // namespace circuit::view
