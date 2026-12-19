// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/equippable.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <utility>

namespace circuit::gameplay::equipment {

std::optional<Slot> on_use(const contracts::ItemStack& hand, const GameData* data) {
    if (hand.empty()) return {};
    if (contracts::removes_equippable(hand.components)) return {};
    if (contracts::has_equippable(hand.components)) {
        const auto custom = contracts::equippable(hand.components);
        if (!custom || !custom->swappable) return {};
        // Only the newer release applies the wearer restriction to a
        // player's own use. Resolve named sets against the active pack.
        if (hand.components.protocol() == 772) {
            const auto& allowed = custom->allowed_entities;
            const auto player = allowed.allows_player(772);
            if (player ? !*player : (!data || allowed.tag.empty() || !data->player_type_tags.contains(allowed.tag)))
                return {};
        }
        // The component and the equipment packet use different slot orders.
        using enum contracts::EquipSlot;
        switch (custom->slot) {
        case head: return Slot::head;
        case chest: return Slot::chest;
        case legs: return Slot::legs;
        case feet: return Slot::feet;
        case offhand: return Slot::offhand;
        case mainhand: return Slot::mainhand;
        case body: case saddle: return {};
        }
        return {};
    }
    const auto* piece = wearable(hand.item);
    if (!piece || !piece->swappable) return {};
    return piece->slot;
}

std::optional<Slot> swap_on_use(std::array<contracts::ItemStack, contracts::player_slots>& slots,
                                std::uint8_t from, bool survival, const GameData* data, std::uint8_t held,
                                contracts::ItemStack* overflow) {
    if (overflow) *overflow = {};
    if (held > 8 || (from != contracts::offhand_slot && from != contracts::hotbar_first + held)) return {};
    auto& hand = slots[from];
    const auto target = on_use(hand, data);
    if (!target) return {};
    const auto to = inventory_slot(*target, held);
    auto& old = slots[to];
    if (to == from || hand.same_kind(old)) return {};
    if (survival && data && data->enchanted_with(old.components, &enchantments::Effects::prevent_armor_change))
        return {};
    if (hand.count == 1) {
        if (!survival && old.empty()) old = hand;
        else std::swap(old, hand);
        return target;
    }

    // Custom components can make stackable items wearable. Return the
    // previous equipment through the regular pickup order. Do not leave
    // half an exchange in the caller's inventory on failure.
    auto piece = hand;
    piece.count = 1;
    if (old.empty()) {
        old = std::move(piece);
        if (survival) --hand.count;
        return target;
    }
    PlayerInventory copy{};
    copy.slots = slots;
    if (survival) --copy.slots[from].count;
    copy.slots[to] = std::move(piece);
    const auto left = player::insert(copy, old, static_cast<std::uint8_t>(contracts::hotbar_first + held));
    if (survival && !left.empty()) {
        if (!overflow) return {};
        *overflow = left;
    }
    slots = std::move(copy.slots);
    return target;
}

} // namespace circuit::gameplay::equipment
