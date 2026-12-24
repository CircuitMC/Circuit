// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/actor_state.hpp>
#include <circuit/gameplay/vibration.hpp>
#include <algorithm>
#include <memory>
#include <vector>

namespace circuit::gameplay {

enum class WardenAction : std::uint8_t { idle, emerge, dig, sniff, roar, sonic };
struct WardenSuspect {
    entity::Uuid uuid{};
    std::uint8_t anger{};
    bool operator==(const WardenSuspect&) const = default;
};

// Suspects are kept in persistent UUID order. The displayed value changes
// at a slower cadence than the underlying scores.
struct WardenState {
    std::vector<WardenSuspect> suspects;
    std::optional<vibration::Pending> pending;
    contracts::BlockPos disturbance{};
    std::uint16_t dig_cooldown{}, sonic_cooldown{}, sniff_cooldown{};
    std::uint8_t vibration_cooldown{}, projectile_cooldown{}, touch_cooldown{}, disturbance_ticks{};
    std::uint8_t visible_anger{}, action_ticks{};
    WardenAction action{};

    [[nodiscard]] static constexpr unsigned duration(WardenAction a) noexcept {
        switch (a) {
        case WardenAction::idle: return 0;
        case WardenAction::emerge: return 134;
        // Include the opening pose. A charge opened at turn 201
        // fires at 236 and releases its attack at turn 262.
        case WardenAction::dig: return 101;
        case WardenAction::sniff: return 84;
        case WardenAction::roar: return 85;
        case WardenAction::sonic: return 61;
        }
        return 0;
    }
    [[nodiscard]] bool buried() const noexcept {
        return action == WardenAction::emerge || action == WardenAction::dig;
    }
    [[nodiscard]] bool valid() const noexcept {
        if (action > WardenAction::sonic || (action == WardenAction::idle) != !action_ticks ||
            action_ticks > duration(action) || dig_cooldown > 1200 || sonic_cooldown > 200 ||
            vibration_cooldown > 40 || projectile_cooldown > 100 || touch_cooldown > 20 ||
            disturbance_ticks > 100 ||
            visible_anger > 150 || suspects.size() > 65535) return false;
        if (!disturbance_ticks && disturbance != contracts::BlockPos{}) return false;
        if (disturbance_ticks && (!contracts::within_border(disturbance) ||
                                  disturbance.y < -4096 || disturbance.y >= 4096)) return false;
        if (pending && !vibration::Sensor{true, 0, pending}.valid()) return false;
        entity::Uuid previous{};
        for (const auto& entry : suspects) {
            if (entry.uuid <= previous || !entry.anger || entry.anger > 150) return false;
            previous = entry.uuid;
        }
        return true;
    }
    bool operator==(const WardenState&) const = default;
};

// The listener and suspicion list are exclusive to this species. Copy
// them by value on snapshots without enlarging the common Entity record.
using WardenRecord = ActorState<WardenState>;

} // namespace circuit::gameplay
