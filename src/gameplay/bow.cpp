// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/bow.hpp>
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/world_types.hpp>

namespace circuit::gameplay {

std::optional<std::uint8_t> bow_ammunition(const PlayerInventory& inv) {
    const auto arrow = [&](std::uint8_t slot) {
        const auto& stack = inv.slots[slot];
        return !stack.empty() && (stack.item == items::arrow || stack.item == items::tipped_arrow || stack.item == items::spectral_arrow);
    };
    if (arrow(contracts::offhand_slot)) return contracts::offhand_slot;
    if (inv.avatar && inv.avatar->held < 9) {
        const auto hand = static_cast<std::uint8_t>(contracts::hotbar_first + inv.avatar->held);
        if (arrow(hand)) return hand;
    }
    for (auto i = contracts::hotbar_first; i < contracts::offhand_slot; ++i)
        if (arrow(i)) return i;
    for (std::uint8_t i = 9; i < contracts::hotbar_first; ++i)
        if (arrow(i)) return i;
    return {};
}

namespace {
struct Ammunition {
    std::optional<std::uint8_t> slot;
    bool intangible{};
};

// Resolve once per admission or release. Recheck the hand and the stack
// on release, since earlier commands in this tick may have changed both.
std::optional<Ammunition> resolve_ammo(const PlayerInventory& inv, std::uint8_t slot, bool creative, const GameData* data) {
    if (slot < contracts::hotbar_first || slot > contracts::offhand_slot) return {};
    const auto& bow = inv.slots[slot];
    if (bow.empty() || bow.item != items::bow) return {};
    const auto ammo = bow_ammunition(inv);
    if (!ammo) {
        if (creative) return Ammunition{};
        return {};
    }
    const auto& arrow = inv.slots[*ammo];
    if (arrow.damage) return {};
    if (arrow.item == items::arrow && arrow.components.empty()) return Ammunition{ammo};
    if (data && data->arrow_effects_of)
        if (const auto result = data->arrow_effects_of(arrow)) return Ammunition{ammo, result->intangible};
    return {};
}
} // namespace

bool can_draw_bow(const PlayerInventory& inv, std::uint8_t slot, bool creative, const GameData* data) {
    return resolve_ammo(inv, slot, creative, data).has_value();
}

bool in_arrow_pickup_range(contracts::Vec3 feet, std::int32_t pose, contracts::Vec3 arrow) noexcept {
    // The dimensions are rounded to single precision before expanding.
    // This is observable even for a standing player at a distance of 1.55.
    const auto width = pose == 2 ? 0.2f : 0.6f;
    const auto height = pose == 2 ? 0.2f : pose == 3 ? 0.6f : pose == 5 ? 1.5f : 1.8f;
    const auto reach = physics::box_at(feet, width, height).inflate(1.0, 0.5, 1.0);
    return reach.intersects(physics::box_at(arrow, 0.5, 0.5));
}
} // namespace circuit::gameplay
