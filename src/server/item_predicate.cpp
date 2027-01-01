// SPDX-License-Identifier: AGPL-3.0-only
#include "item_predicate.hpp"
#include <circuit/contracts/commands.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/protocol/components.hpp>
#include <algorithm>
#include <charconv>

namespace circuit::server {
using namespace contracts;
namespace items = gameplay::items;
namespace equipment = gameplay::equipment;

// Player-menu slots have no equipment or container number here. These
// private indices never enter a command receipt or an actor operation.
constexpr int cursor = -1, crafting = -5;

std::optional<std::uint8_t> ItemSlot::index(std::uint8_t held) const {
    if (number == cursor) return player_slots;
    if (number >= crafting && number < crafting + 4) return 1 + number - crafting;
    if (number >= 200 && number < 200 + ender_slots) return ender_first + number - 200;
    if (number >= 0 && number < 9) return hotbar_first + number;
    if (number >= 9 && number < hotbar_first) return number;
    if (number == 98 && held < 9) return hotbar_first + held;
    if (number == 99) return offhand_slot;
    if (extra && (number == 105 || number == 106)) return extra_equipment_first + (number - 105);
    if (number >= 100 && number <= 103) return 8 - (number - 100);
    return {};
}

bool ItemSlot::allows(const ItemStack& stack) const {
    if (extra) return equipment::accepts_extra(index(0).value_or(0), stack);
    // The head slot accepts arbitrary stacks. The three other wearable
    // slots check the item's designated equipment slot.
    if (stack.empty() || number < 100 || number > 102) return true;
    const auto* worn = equipment::wearable(stack.item);
    return worn && equipment::inventory_slot(worn->slot, 0) == index(0);
}

const ItemStack* ItemSlot::read(const gameplay::PlayerInventory& inventory, std::uint8_t held) const {
    if (const auto slot = index(held)) {
        if (*slot == player_slots) return &inventory.cursor;
        if (*slot >= extra_equipment_first) return &inventory.extra_equipment[*slot - extra_equipment_first];
        if (*slot >= ender_first) return &inventory.ender[*slot - ender_first];
        return &inventory.slots[*slot];
    }
    return nullptr;
}

std::optional<ItemSlot> parse_item_slot(std::string_view word, bool modern) {
    if (word == "player.cursor") return ItemSlot{cursor};
    if (word == "weapon" || word == "weapon.mainhand") return ItemSlot{98};
    if (word == "weapon.offhand") return ItemSlot{99};
    if (word == "armor.feet") return ItemSlot{100};
    if (word == "armor.legs") return ItemSlot{101};
    if (word == "armor.chest") return ItemSlot{102};
    if (word == "armor.head") return ItemSlot{103};
    if (word == "armor.body") return ItemSlot{105, modern};
    if (modern && word == "saddle") return ItemSlot{106, true};
    if (!modern && word == "horse.saddle") return ItemSlot{400};
    if (word == "horse.chest") return ItemSlot{499};
    if (word == "contents") return ItemSlot{0};
    const auto indexed = [&](std::string_view prefix, int start, int size) -> std::optional<ItemSlot> {
        if (!word.starts_with(prefix)) return {};
        const auto suffix = word.substr(prefix.size());
        if (suffix.empty() || (suffix.size() > 1 && suffix.front() == '0')) return {};
        unsigned i{};
        const auto [end, error] = std::from_chars(suffix.data(), suffix.data() + suffix.size(), i);
        if (error != std::errc{} || end != suffix.data() + suffix.size() || i >= static_cast<unsigned>(size))
            return {};
        return ItemSlot{start + static_cast<int>(i)};
    };
    if (word.starts_with("player.crafting.")) return indexed("player.crafting.", crafting, 4);
    if (word.starts_with("hotbar.")) return indexed("hotbar.", 0, 9);
    if (word.starts_with("inventory.")) return indexed("inventory.", 9, 27);
    if (word.starts_with("enderchest.")) return indexed("enderchest.", 200, ender_slots);
    if (word.starts_with("horse.")) return indexed("horse.", 500, 15);
    if (word.starts_with("villager.")) return indexed("villager.", 300, 8);
    return indexed("container.", 0, 54);
}
bool ItemMatcher::matches(const ItemStack& stack) const {
    if (stack.empty() || (item && *item != stack.item) || (count && *count != stack.count)) return false;
    if (filter && !filter->accept(stack, parts)) return false;
    if (!members) return true;
    const auto* info = items::info(stack.item);
    return info && std::binary_search(members->begin(), members->end(), info->name);
}

CommandFailure ItemPredicate::unbound(std::size_t start, std::size_t end) const {
    if (tag.empty() && filter && !filter->faults.empty()) {
        auto out = filter->faults.front();
        if (out.cursor) *out.cursor += start;
        return out;
    }
    return {"arguments.item.tag.unknown", {tag}, end};
}

std::optional<ItemMatcher> ItemPredicate::bind(const data::DataPacks* packs,
                                               const protocol::ComponentContext* context) const {
    ItemMatcher matcher{item, count};
    if (filter) {
        for (const auto& [registry, name, id] : filter->registry)
            if (!context || !context->id_of || context->id_of(registry, name) != id) return {};
        for (const auto& key : filter->block_tags)
            if (!context || !context->has_block_tag || !context->has_block_tag(key)) return {};
        for (const auto& [component, value] : filter->parts) {
            static const data::DataPacks none;
            // Functions are checked before the data is complete.
            auto& part = matcher.parts.emplace_back([](const ItemStack&) { return false; });
            if (!context || !context->part_test) continue;
            part = context->part_test(component, value, packs ? *packs : none);
            if (!part) return {};
        }
        matcher.filter = filter;
    }
    if (!tag.empty()) {
        if (!packs) return {};
        matcher.members = packs->tag("item", tag);
        if (!matcher.members) return {};
    }
    return matcher;
}

CommandFailure ItemPredicateError::at(std::size_t start) const {
    auto out = failure;
    if (out.key.empty()) {
        out = {std::string(key), {}, offset};
        if (!name.empty()) out.arguments.push_back(name);
    }
    if (out.cursor) *out.cursor += start;
    return out;
}

std::expected<ItemPredicate, ItemPredicateError>
parse_item_predicate(std::string_view word, const protocol::ContentTables& tables) {
    ItemPredicate result;
    const auto bracket = word.find('[');
    auto id = word.substr(0, bracket);
    const auto end_of_name = id.starts_with('*') ? 1 : id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_.-:/", id.starts_with('#'));
    if (end_of_name < id.size() && end_of_name > std::size_t(id.starts_with('#')))
        return std::unexpected(ItemPredicateError{"command.expected.separator", end_of_name});
    if (bracket != word.npos) {
        auto filter = word.substr(bracket);
        const auto invalid = std::unexpected(ItemPredicateError{"command.unknown.argument", bracket});
        if (filter.starts_with("[minecraft:count=")) filter.remove_prefix(17);
        else if (filter.starts_with("[count=")) filter.remove_prefix(7);
        else return invalid;
        if (!filter.ends_with(']')) return invalid;
        filter.remove_suffix(1);
        unsigned count{};
        const auto [end, error] = std::from_chars(filter.data(), filter.data() + filter.size(), count);
        if (error != std::errc{} || end != filter.data() + filter.size() || !count || count > max_stack_size)
            return invalid;
        result.count = static_cast<std::uint8_t>(count);
    }
    if (id == "*") return result;
    const bool tagged = id.starts_with('#');
    if (tagged) id.remove_prefix(1);
    if (!protocol::valid_identifier(id)) return std::unexpected(ItemPredicateError{"argument.id.invalid", tagged});
    if (id.starts_with(':')) id.remove_prefix(1);
    const auto name = (id.contains(':') ? "" : "minecraft:") + std::string(id);
    if (tagged) result.tag = name;
    else if (name == "minecraft:air") result.item = 0;
    else {
        result.item = items::by_name(name);
        if (!result.item || !tables.item_id(name))
            return std::unexpected(ItemPredicateError{"argument.item.id.invalid", word.size(), name});
    }
    return result;
}

std::optional<ItemSlots> parse_item_slots(std::string_view word, bool modern) {
    if (word == "player.crafting.*") return ItemSlots{crafting, crafting + 3};
    if (word == "hotbar.*") return ItemSlots{0, 8};
    if (word == "container.*") return ItemSlots{0, 35};
    if (word == "inventory.*") return ItemSlots{9, 35};
    if (word == "weapon.*") return ItemSlots{98, 99};
    if (word == "armor.*") return ItemSlots{100, 103, modern};
    if (word == "horse.*") return ItemSlots{500, 514};
    if (word == "villager.*") return ItemSlots{300, 307};
    if (word == "enderchest.*") return ItemSlots{200, 200 + ender_slots - 1};
    const auto slot = parse_item_slot(word, modern);
    if (!slot) return {};
    return ItemSlots{slot->number, slot->number, slot->extra};
}

std::optional<int> ItemSlots::count(const gameplay::PlayerInventory& inventory, std::uint8_t held,
                                     const ItemMatcher& predicate) const {
    int matches{};
    for (int number = first; number <= last; ++number) {
        const auto* stack = ItemSlot{number, extra && number >= 105}.read(inventory, held);
        // Long container ranges and older armor.body have no storage on a player.
        if (!stack && ((number >= 36 && number < 54) || number == 105 || number >= 300)) continue;
        if (!stack) return {};
        if (predicate.matches(*stack)) matches += stack->count;
    }
    // The armor wildcard includes body but skips saddle and slot 104.
    if (extra && first == 100 && last == 103 && predicate.matches(inventory.extra_equipment[0]))
        matches += inventory.extra_equipment[0].count;
    return matches;
}

} // namespace circuit::server
