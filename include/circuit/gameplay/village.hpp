// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/villager.hpp>
#include <circuit/gameplay/actor_state.hpp>
#include <circuit/gameplay/door_keeping.hpp>

namespace circuit::gameplay {

using contracts::VillageSite;
using contracts::GossipType;
using contracts::gossip_types;
using contracts::VillageGossip;

// A conversion carries profession, XP, trades and gossip across species.
// The remaining fields describe exactly one side of the transition.
struct VillageState {
    contracts::VillageProfile profile{};
    std::vector<VillageGossip> gossips{};
    std::vector<contracts::ItemStack> inventory{};
    std::optional<VillageSite> home{}, work{}, meeting{}, potential_job{};
    std::optional<std::int64_t> last_work{}, last_slept{}, last_woken{};
    std::int64_t restock{}, decay{};
    // Native checkpoints remember the last observed solar day independently
    // of the elapsed game ticks used by the workstation cooldown.
    std::optional<std::int64_t> stock_day{};
    contracts::EntityId mate{};
    void stop_courtship() noexcept {
        breeding = 0;
        mate = {};
    }
    std::int32_t age{}, forced_age{}, curing{-1};
    contracts::PlayerKey healer{};
    std::uint16_t golem_delay{}, panic{}, breeding{}, assignment{};
    // A failed search resumes after the jobs already tried. A remembered
    // workstation can outlive its reservation when the block is replaced.
    std::uint8_t skipped_jobs{};
    // Ticks until the villager gives up its next gift to a hero of the
    // village. All but those of the try pass only while a hero is seen; zero
    // before the first meeting.
    static constexpr std::uint16_t gift_attempt = 100, longest_gift_delay = 6600 + gift_attempt;
    std::uint16_t gift_delay{};
    DoorKeeping doors{};
    bool released_work{}, returning_home{};
    std::uint8_t food{}, restocks{}, promotion{}, refusal{}, restored_hurt{};
    bool can_pick_up{}, speed_attribute{}, cooled{}, sleeping{}, empty_offers{}, empty_gossips{};
    // Attribute order in a native list is observable even for equal values.
    // A zero count uses the release's default order.
    std::array<std::uint8_t, 4> attributes{};
    // One-based position of a saved attack attribute among base values.
    std::uint8_t attack_attribute{};
    [[nodiscard]] bool valid(bool zombie) const noexcept;
    [[nodiscard]] bool compatible(std::int32_t protocol) const noexcept;
    bool operator==(const VillageState&) const = default;
};

// Keep ordinary zombies and other ground actors at their existing size.
using VillageRecord = ActorState<VillageState>;

} // namespace circuit::gameplay
