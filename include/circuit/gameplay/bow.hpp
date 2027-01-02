// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/stance.hpp>
#include <cstdint>
#include <optional>

namespace circuit::gameplay {
struct PlayerInventory;
struct GameData;

// Return the preferred projectile even if its own effects cannot yet be
// simulated. Never skip a special arrow to spend a different stack.
[[nodiscard]] std::optional<std::uint8_t> bow_ammunition(const PlayerInventory& inventory);
[[nodiscard]] bool can_draw_bow(const PlayerInventory& inventory, std::uint8_t slot, bool creative,
                                const GameData* data = nullptr);
struct CrossbowUse {
    bool charged{};
    std::uint16_t ticks{};
    std::uint8_t quick_charge{};
};
[[nodiscard]] std::optional<CrossbowUse> crossbow_use(const PlayerInventory&, std::uint8_t slot, bool creative,
                                                       const GameData*);
// The view suggests pickups, the simulation checks them again in order.
[[nodiscard]] bool in_arrow_pickup_range(contracts::Vec3 feet, player::Stance pose, contracts::Vec3 arrow) noexcept;
} // namespace circuit::gameplay
