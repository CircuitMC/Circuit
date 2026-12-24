// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <format>
#include <string>

// Every stack of a block entity, entity or player that Anvil saves. `f` is
// called with the stack, whether its count may exceed the item's own limit
// where it is saved, and where it is; it returns whether it changed the stack.
// Records shared between copies are replaced only after a change.
namespace circuit::server::anvil::item_walk {
using contracts::ItemStack;

template<class Slots, class F>
bool each(Slots& slots, bool loose, std::string_view label, F& f) {
    bool changed{};
    for (std::size_t i = 0; i < std::size(slots); ++i)
        if (!slots[i].empty()) changed |= f(slots[i], loose, std::format("{} {}", label, i));
    return changed;
}
template<class F>
bool one(ItemStack& stack, std::string_view label, F& f) {
    return !stack.empty() && f(stack, true, std::string(label));
}

template<class F>
bool block(gameplay::BlockEntity& be, F&& f) {
    bool changed = each(be.slots, false, "slot", f);
    if (be.treasure && !be.treasure->item.empty()) {
        auto copy = *be.treasure;
        if (f(copy.item, false, std::string("buried item"))) {
            be.treasure = contracts::Brushable(std::move(copy));
            changed = true;
        }
    }
    if (const auto* vault = be.trial.vault()) {
        auto copy = *vault;
        bool any = !copy.key.empty() && f(copy.key, false, std::string("key item"));
        any |= each(copy.pending, false, "reward", f);
        any |= !copy.display.empty() && f(copy.display, false, std::string("displayed item"));
        if (any) be.trial = contracts::trial::Record(std::move(copy));
        changed |= any;
    }
    return changed;
}

template<class F>
bool entity(gameplay::Entity& e, F&& f) {
    using enum gameplay::EntityKind;
    if (!e.matches_kind()) return false;
    const auto thrown = [&](auto& flight) { return flight && one(flight->projectile, "projectile", f); };
    bool changed{};
    switch (e.kind) {
    case item: return !e.item().stack.empty() && f(e.item().stack, false, std::string("item"));
    case arrow:
        if (auto& shot = e.arrow().shot) {
            changed = one(shot->projectile, "projectile", f);
            changed |= one(shot->weapon, "weapon", f);
        }
        return changed;
    case snowball: return thrown(e.snowball().thrown);
    case egg: return thrown(e.egg().thrown);
    case experience_bottle: return thrown(e.experience_bottle().thrown);
    case ender_pearl: return thrown(e.ender_pearl().thrown);
    case splash: return thrown(e.splash().thrown);
    case trident: return one(e.trident().projectile, "projectile", f);
    case firework_rocket: return one(e.rocket().projectile, "projectile", f);
    case eye_of_ender: return one(e.eye().item, "item", f);
    case ominous_item_spawner: return one(e.ominous_item().item, "item", f);
    case area_effect_cloud: {
        if (e.area_cloud().potion.read().potion.empty()) return false;
        return one(e.area_cloud().potion.edit().potion, "potion", f);
    }
    case pig: {
        if (e.animal().pig.read().saddle.empty()) return false;
        return one(e.animal().pig.edit().saddle, "saddle", f);
    }
    default: break;
    }
    if (e.fireball_family()) return one(e.fireball().item, "item", f);
    if (e.hanging()) return one(e.wall().object.item, "item", f);
    if (e.exhibition()) return one(e.exhibit().object.item, "item", f);
    if (e.is_vehicle()) {
        if (!e.vehicle_load() || e.vehicle_load()->slots.empty()) return false;
        auto copy = *e.vehicle_load();
        if (!each(copy.slots, false, "slot", f)) return false;
        e.vehicle_load() = gameplay::CartRecord(std::move(copy));
        return true;
    }
    if (e.undead_family()) {
        auto profile = e.undead().loadout.get();
        if (each(profile.equipment, true, "equipment slot", f)) changed |= e.undead().loadout.set(std::move(profile));
    }
    if (gameplay::equipped_kind(e.kind)) {
        auto& profile = e.mob().edit_equipped().profile;
        changed |= each(profile.gear, true, "equipment slot", f);
        changed |= each(profile.inventory, true, "inventory slot", f);
    }
    if (e.village_family() || e.merchant_actor()) {
        auto& state = e.edit_resident();
        changed |= each(state.inventory, true, "inventory slot", f);
        for (std::size_t i = 0; i < state.profile.offers.size(); ++i) {
            auto& offer = state.profile.offers[i];
            changed |= one(offer.buy, std::format("offer {} price", i), f);
            changed |= one(offer.second, std::format("offer {} second price", i), f);
            changed |= one(offer.sell, std::format("offer {} result", i), f);
        }
    }
    return changed;
}

// Items in an open menu are left to the check that asks to close it.
template<class F>
bool player(gameplay::PlayerInventory& p, F&& f) {
    bool changed = each(p.slots, false, "slot", f);
    changed |= each(p.ender, false, "ender chest slot", f);
    changed |= each(p.extra_equipment, false, "extra equipment slot", f);
    for (auto& pearl : p.pearls) changed |= one(pearl.projectile, "ender pearl", f);
    for (auto& e : p.saved_boat)
        changed |= entity(e, [&](ItemStack& stack, bool loose, const std::string& where) {
            return f(stack, loose, std::format("vehicle {}, {}", gameplay::entity_kind_name(e.kind), where));
        });
    return changed;
}

} // namespace circuit::server::anvil::item_walk
