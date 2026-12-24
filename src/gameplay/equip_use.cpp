// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/contracts/equippable.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <utility>

namespace circuit::gameplay::equipment {

namespace {
bool allowed_player(const contracts::EquipEntitySet& allowed, std::int32_t protocol, const GameData* data) {
    if (const auto player = allowed.allows_player(protocol)) return *player;
    return data && !allowed.tag.empty() && data->player_type_tags.contains(allowed.tag);
}
} // namespace

// The component and the equipment packet use different slot orders.
std::optional<Slot> personal_slot(contracts::EquipSlot slot) noexcept {
    using enum contracts::EquipSlot;
    switch (slot) {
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

std::optional<contracts::EquipSlot> on_dispense(
    const contracts::ItemStack& item, std::int32_t protocol, const GameData* data) {
    if (item.empty() || contracts::removes_equippable(item.components)) return {};
    if (contracts::has_equippable(item.components)) {
        const auto custom = contracts::equippable(item.components);
        if (!custom || !custom->dispensable || item.components.protocol() != protocol ||
            !allowed_player(custom->allowed_entities, protocol, data)) return {};
        if (protocol == 769 && !personal_slot(custom->slot)) return {};
        return custom->slot;
    }
    using enum contracts::EquipSlot;
    if (item.item == items::shield) return offhand;
    if (const auto* piece = wearable(item.item)) {
        switch (piece->slot) {
        case Slot::mainhand: return mainhand;
        case Slot::offhand: return offhand;
        case Slot::feet: return feet;
        case Slot::legs: return legs;
        case Slot::chest: return chest;
        case Slot::head: return head;
        }
    }
    return {};
}

std::optional<Slot> on_use(const contracts::ItemStack& hand, const GameData* data) {
    if (hand.empty()) return {};
    if (contracts::removes_equippable(hand.components)) return {};
    if (contracts::has_equippable(hand.components)) {
        const auto custom = contracts::equippable(hand.components);
        if (!custom || !custom->swappable) return {};
        // Only the newer release checks this restriction on right click.
        if (hand.components.protocol() == 772 && !allowed_player(custom->allowed_entities, 772, data)) return {};
        return personal_slot(custom->slot);
    }
    const auto* piece = wearable(hand.item);
    if (!piece || !piece->swappable) return {};
    return piece->slot;
}

namespace {
std::optional<std::uint8_t> extra_slot(contracts::EquipSlot slot) noexcept {
    if (slot == contracts::EquipSlot::body) return contracts::extra_equipment_first;
    if (slot == contracts::EquipSlot::saddle) return contracts::extra_equipment_first + 1;
    return {};
}

bool exchange(std::array<contracts::ItemStack, contracts::player_slots>& slots, std::uint8_t from,
              contracts::ItemStack& old, std::optional<std::uint8_t> ordinary, bool survival,
              const GameData* data, std::uint8_t held, contracts::ItemStack* overflow) {
    auto& hand = slots[from];
    if (hand.same_kind(old)) return false;
    if (survival && data && data->enchanted_with(old.components, &enchantments::Effects::prevent_armor_change))
        return false;
    if (hand.count == 1) {
        if (!survival && old.empty()) old = hand;
        else std::swap(old, hand);
        return true;
    }

    // Custom components can make stackable items wearable. Return the
    // previous equipment through the regular pickup order. Do not leave
    // half an exchange in the caller's inventory on failure.
    auto piece = hand;
    piece.count = 1;
    if (old.empty()) {
        old = std::move(piece);
        if (survival) --hand.count;
        return true;
    }
    PlayerInventory copy{};
    copy.slots = slots;
    if (survival) --copy.slots[from].count;
    if (ordinary) copy.slots[*ordinary] = std::move(piece);
    const auto left = player::insert(copy, old, static_cast<std::uint8_t>(contracts::hotbar_first + held));
    if (survival && !left.empty()) {
        if (!overflow) return false;
        *overflow = left;
    }
    if (!ordinary) old = std::move(piece);
    slots = std::move(copy.slots);
    return true;
}
} // namespace

bool accepts_extra(std::uint8_t receipt, const contracts::ItemStack& stack) {
    if (receipt < contracts::extra_equipment_first ||
        receipt >= contracts::extra_equipment_first + contracts::extra_equipment_slots) return false;
    if (stack.empty()) return stack == contracts::ItemStack{};
    if (contracts::removes_equippable(stack.components)) return false;
    if (contracts::has_equippable(stack.components)) {
        const auto custom = contracts::equippable(stack.components);
        return stack.components.protocol() == 772 && custom && extra_slot(custom->slot) == receipt;
    }
    if (receipt != contracts::extra_equipment_first) return stack.item == items::saddle;
    switch (stack.item) {
    case items::leather_horse_armor: case items::iron_horse_armor: case items::golden_horse_armor:
    case items::diamond_horse_armor: case items::wolf_armor:
    case items::black_carpet: case items::blue_carpet: case items::brown_carpet: case items::cyan_carpet:
    case items::gray_carpet: case items::green_carpet: case items::light_blue_carpet: case items::light_gray_carpet:
    case items::lime_carpet: case items::magenta_carpet: case items::orange_carpet: case items::pink_carpet:
    case items::purple_carpet: case items::red_carpet: case items::white_carpet: case items::yellow_carpet:
        return true;
    default: return false;
    }
}

std::optional<std::uint8_t> extra_on_use(const contracts::ItemStack& hand, const GameData* data) {
    if (hand.empty() || hand.components.protocol() != 772) return {};
    const auto custom = contracts::equippable(hand.components);
    if (!custom || !custom->swappable || !allowed_player(custom->allowed_entities, 772, data)) return {};
    return extra_slot(custom->slot);
}

std::optional<std::uint8_t> swap_extra_on_use(
    std::array<contracts::ItemStack, contracts::player_slots>& slots,
    std::array<contracts::ItemStack, contracts::extra_equipment_slots>& extra,
    std::uint8_t from, bool survival, const GameData* data, std::uint8_t held, contracts::ItemStack* overflow) {
    if (overflow) *overflow = {};
    if (held > 8 || (from != contracts::offhand_slot && from != contracts::hotbar_first + held)) return {};
    const auto target = extra_on_use(slots[from], data);
    if (!target || !exchange(slots, from, extra[*target - contracts::extra_equipment_first], {},
                             survival, data, held, overflow)) return {};
    return target;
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
    if (to == from || !exchange(slots, from, slots[to], to, survival, data, held, overflow)) return {};
    return target;
}

} // namespace circuit::gameplay::equipment
