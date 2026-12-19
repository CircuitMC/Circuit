// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::player {
[[nodiscard]] Attributes attributes(const PlayerInventory&, const GameData*, const contracts::ItemStack* hand);

template <class F>
void enchanted(const GameData* data, const PlayerInventory& inv, const PlayerAvatar& p, F f, const contracts::ItemStack* hand = nullptr) {
    if (!data || !data->enchantments_of) return;
    for (std::size_t i = 0; i < equipment::slot_count; ++i) {
        const auto slot = static_cast<equipment::Slot>(i);
        const auto& stack = hand && slot == equipment::Slot::mainhand ? *hand : inv.slots[equipment::inventory_slot(slot, p.held)];
        if (stack.empty()) continue;
        for (const auto& [id, level] : data->enchantments_of(stack.components, false)) {
            const auto it = data->enchantment_effects.find(id);
            if (it != data->enchantment_effects.end() && (it->second.slots & enchantments::slot_bit(slot)))
                f(i, it->second, level);
        }
    }
}

living::Hit hit(RuleContext&, PlayerInventory&, PlayerAvatar&, Harm, float amount, bool direct = false, double fall_distance = 0,
                std::optional<contracts::BlockPos> source = {});
void damage_slot(RuleContext&, PlayerInventory&, std::uint8_t slot, std::int32_t amount);
std::int32_t wear(RuleContext&, const contracts::ItemStack&, std::int32_t amount);
bool can_crit(RuleContext&, const PlayerAvatar&);
} // namespace circuit::gameplay::player
