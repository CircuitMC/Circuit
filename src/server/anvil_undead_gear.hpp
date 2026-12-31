// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "anvil_projectiles.hpp"
#include <array>

namespace circuit::server::anvil::living_nbt {
using protocol::nbt::Tag;
using protocol::nbt::TagType;
inline constexpr std::array slots{"mainhand", "offhand", "feet", "legs", "chest", "head"};

inline bool write_gear(Tag& out, const gameplay::UndeadProfile& gear, int protocol,
                       const decltype(projectiles::Projection::item)& save, bool region) {
    Tag equipment = Tag::compound(), chances = Tag::compound();
    for (std::size_t i = 0; i < slots.size(); ++i) {
        auto stack = Tag::compound();
        const auto& held = gear.equipment[i];
        if (!held.empty()) {
            if (!save) return false;
            auto item = save(held);
            if (!item) return false;
            stack = std::move(*item);
        }
        const auto chance = gear.drop_chances[i];
        if (protocol == 769) {
            const std::string part = i < 2 ? "Hand" : "Armor";
            if (!i || i == 2) {
                equipment = Tag::list(TagType::compound);
                chances = Tag::list(TagType::float_);
            }
            equipment.push(std::move(stack));
            chances.push(Tag::float_(chance));
            if (i == 1 || i == 5) {
                out.set(part + "Items", std::move(equipment));
                out.set(part + "DropChances", std::move(chances));
            }
        } else {
            if (!held.empty()) equipment.set(slots[i], std::move(stack));
            // The upgraded world omits .085 even on empty slots, but
            // writes an explicit zero there. Keep both in region files.
            if (chance != (!region && held.empty() ? 0.f : .085f))
                chances.set(slots[i], Tag::float_(chance));
        }
    }
    if (protocol == 772) {
        if (!equipment.keys().empty()) out.set("equipment", std::move(equipment));
        if (!chances.keys().empty()) out.set("drop_chances", std::move(chances));
    }
    return true;
}

inline bool gear_fields(const Tag& source, gameplay::UndeadProfile& gear, int protocol, const projectiles::Stacks& stacks) {
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const Tag* item{};
        const Tag* chance{};
        if (protocol == 769) {
            const std::string part = i < 2 ? "Hand" : "Armor";
            const auto offset = i < 2 ? i : i - 2;
            const auto list = source.find(part + "Items"), chances = source.find(part + "DropChances");
            if (!list || !chances || list->items().size() <= offset || chances->items().size() <= offset) return false;
            item = &list->items()[offset];
            chance = &chances->items()[offset];
        } else {
            if (const auto list = source.find("equipment")) item = list->find(slots[i]);
            if (const auto chances = source.find("drop_chances")) chance = chances->find(slots[i]);
        }
        if (item && !item->keys().empty()) {
            auto stack = stacks.load(*item);
            if (!stack || stack->empty()) return false;
            gear.equipment[i] = std::move(*stack);
        }
        if (chance && chance->type() != TagType::float_) return false;
        gear.drop_chances[i] = chance ? static_cast<float>(chance->real()) : .085f;
    }
    return gear.valid();
}

inline void modifier(Tag& modifiers, std::string_view id, double amount, std::string operation) {
    auto& mod = modifiers.push(Tag::compound());
    mod.set("id", Tag::string("minecraft:" + std::string(id)));
    mod.set("operation", Tag::string(std::move(operation)));
    mod.set("amount", Tag::double_(amount));
}

} // namespace circuit::server::anvil::living_nbt
