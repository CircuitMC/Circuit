// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <string>
#include <circuit/contracts/ids.hpp>
#include <circuit/entity/uuid.hpp>
#include <bit>
#include <cstdint>
#include <memory>
#include <optional>

namespace circuit::gameplay {

// Imported velocity and display timers survive a save before the first
// connection. They stop being authoritative at the first live transition.
// Active gliding instead owns its velocity in PlayerAvatar::glide.
struct PlayerArrival {
    contracts::Vec3 velocity{};
    std::int32_t hurt_by{};
    std::uint8_t hurt_time{}, death_time{};
    bool operator==(const PlayerArrival&) const = default;
};

// Player credit and the most recent living attacker can belong to
// different actors. The latter UUID can itself refer to a player.
struct PlayerContact {
    contracts::PlayerKey player{};
    entity::Uuid attacker{};
    std::int32_t elapsed{};
    std::uint8_t credit{};
    bool operator==(const PlayerContact&) const = default;
    [[nodiscard]] bool empty() const noexcept { return *this == PlayerContact{}; }
    [[nodiscard]] bool valid() const noexcept {
        return (player != contracts::PlayerKey{} || !credit) && credit <= 100 &&
               (attacker != entity::Uuid{} || !elapsed) && elapsed >= -100 && elapsed <= 100;
    }
};

// Durable player values without counterparts in inventory or living state.
// In particular the death-screen score can differ from total experience.
class PlayerProfile {
    std::shared_ptr<const PlayerArrival> arrival_;
public:
    PlayerContact contact{};
    // Native host metadata. Player files identify users by UUID and
    // obtain the current name again on the next login.
    std::string command_name{};
    std::int32_t score{};
    std::int32_t warning_ticks{}, warning_cooldown{}, warning_level{};
    bool flying{}; // creative flight; spectator flight follows game mode
    std::optional<contracts::Vec3> entered_nether{};

    void add_score(std::int32_t amount) noexcept {
        score = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(score) + static_cast<std::uint32_t>(amount));
    }
    void set_arrival(PlayerArrival arrival) {
        if (arrival == PlayerArrival{}) arrival_.reset();
        else arrival_ = std::make_shared<const PlayerArrival>(arrival);
    }
    [[nodiscard]] const PlayerArrival* arrival() const noexcept { return arrival_.get(); }
    void enter() noexcept { arrival_.reset(); }
    [[nodiscard]] bool empty() const noexcept {
        return !arrival_ && command_name.empty() && contact.empty() && !score && !warning_ticks && !warning_cooldown && !warning_level && !flying && !entered_nether;
    }
    bool operator==(const PlayerProfile& p) const noexcept {
        return command_name == p.command_name && contact == p.contact && score == p.score && warning_ticks == p.warning_ticks && warning_cooldown == p.warning_cooldown &&
               warning_level == p.warning_level && flying == p.flying && entered_nether == p.entered_nether &&
               (arrival_ == p.arrival_ || (arrival_ && p.arrival_ && *arrival_ == *p.arrival_));
    }
};
} // namespace circuit::gameplay
