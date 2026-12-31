// SPDX-License-Identifier: AGPL-3.0-only
#include "world_operation.hpp"
#include <circuit/gameplay/actor_items.hpp>
#include <circuit/gameplay/equip_use.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/items.hpp>

// `item replace` for entities that are not players.
namespace circuit::gameplay {
using namespace contracts;
namespace {
// In the order of equipment packets, which mobs keep.
std::optional<std::size_t> gear_of(int slot) {
    if (slot == 98 || slot == 99) return slot - 98;
    if (slot >= 100 && slot <= 103) return slot - 98;
    if (slot == 105) return 6;
    if (slot == 106 || slot == 400) return 7;
    return {};
}
const CartRecord* cargo(const Entity& e) {
    if (e.kind == EntityKind::minecart) return &e.minecart().load;
    return e.kind == EntityKind::boat ? &e.boat().load : nullptr;
}
// The single stack that a display or a frame shows.
const ItemStack* shown(const Entity& e) {
    if (e.kind == EntityKind::item_display) return &e.exhibit().object.item;
    return e.kind == EntityKind::item_frame || e.kind == EntityKind::glow_item_frame ? &e.wall().object.item : nullptr;
}
std::string_view name_of(const ItemStack& stack) {
    const auto* info = items::info(stack.item);
    return info ? std::string_view(info->name) : std::string_view{};
}
// Recorded: any mob of 1.21.8 takes what is worn on a body. In 1.21.4 a horse
// takes horse armor, and zombies, foxes, donkeys and armor stands nothing.
SlotChange body_takes(const Entity& e, const ItemStack& stack, std::int32_t protocol) {
    if (protocol == 772)
        return stack.empty() || equipment::accepts_extra(extra_equipment_first, stack) ? SlotChange::done : SlotChange::refused;
    if (e.kind == EntityKind::horse)
        return stack.empty() || name_of(stack).ends_with("_horse_armor") ? SlotChange::done : SlotChange::refused;
    return e.kind == EntityKind::wolf || llama_kind(e.kind) || undead_horse(e.kind) ? SlotChange::unsupported : SlotChange::refused;
}
} // namespace

std::optional<ItemStack> actor_item(const Entity& e, int slot) {
    if (const auto* item = shown(e)) return slot ? std::nullopt : std::optional(*item);
    if (slot >= 300 && slot < 308 && e.village_family()) {
        const auto& held = e.resident().inventory;
        const auto i = static_cast<std::size_t>(slot - 300);
        return i < held.size() ? held[i] : ItemStack{};
    }
    if (slot >= 499 && pack_kind(e.kind)) {
        const auto& load = e.mob().equipped().profile.inventory;
        if (slot == 499) return load.empty() ? ItemStack{} : ItemStack{items::chest, 1};
        const auto i = static_cast<std::size_t>(slot - 500);
        return i < load.size() ? std::optional(load[i]) : std::nullopt;
    }
    if (e.kind == EntityKind::item) return slot ? std::nullopt : std::optional(e.item().stack);
    if (const auto* load = cargo(e)) {
        if (slot < 0 || !*load || std::cmp_greater_equal(slot, (*load)->slots.size()) || (*load)->loot) return {};
        return (*load)->slots[slot];
    }
    const auto gear = gear_of(slot);
    if (!gear) return {};
    if (e.undead_family()) return *gear < 6 ? e.undead().loadout.get().equipment[*gear] : ItemStack{};
    if (e.has_ground_body() && !e.spider_or_creeper()) return e.mob().equipped().profile.gear[*gear];
    return ItemStack{};
}

SlotChange set_actor_item(Entity& e, int slot, const ItemStack& stack, std::int32_t protocol) {
    using enum SlotChange;
    if (e.kind == EntityKind::item) {
        if (slot) return refused;
        if (stack.empty()) return unsupported; // It would disappear.
        e.item().stack = stack;
        return entity_payload_fault(e) ? unsupported : done;
    }
    if (shown(e)) {
        if (slot) return refused;
        if (e.kind == EntityKind::item_display) e.exhibit().object.item = stack;
        else {
            // Recorded: a frame keeps one of the stack. The marks of frames on
            // a map are not kept here.
            if (name_of(stack) == "minecraft:filled_map" || name_of(*shown(e)) == "minecraft:filled_map") return unsupported;
            auto& frame = e.wall().object;
            frame.item = stack;
            if (!stack.empty()) frame.item.count = 1;
        }
        return entity_payload_fault(e) ? unsupported : done;
    }
    if (slot >= 300 && slot < 308 && e.village_family()) {
        // Villagers keep what they carry without gaps.
        auto& held = e.edit_resident().inventory;
        const auto i = static_cast<std::size_t>(slot - 300);
        if (i < held.size() && stack.empty()) held.erase(held.begin() + static_cast<std::ptrdiff_t>(i));
        else if (i < held.size()) held[i] = stack;
        else if (!stack.empty()) held.push_back(stack);
        return entity_payload_fault(e) ? unsupported : done;
    }
    if (slot >= 499 && pack_kind(e.kind)) {
        auto& profile = e.mob().edit_equipped().profile;
        auto& load = profile.inventory;
        if (slot == 499) {
            if (!stack.empty() && stack.item == items::chest) {
                if (load.empty()) load.resize(std::get<MountData>(profile.data).columns() * 3);
            } else if (!load.empty() && stack.empty()) load.clear();
            else return refused;
        } else {
            const auto i = static_cast<std::size_t>(slot - 500);
            if (i >= load.size()) return refused;
            load[i] = stack;
        }
        return entity_payload_fault(e) ? unsupported : done;
    }
    if (const auto* load = cargo(e)) {
        if (slot < 0 || !*load || std::cmp_greater_equal(slot, (*load)->slots.size())) return refused;
        if ((*load)->loot) return unsupported;
        auto data = **load;
        data.slots[slot] = stack;
        CartRecord next(std::move(data));
        if (e.kind == EntityKind::minecart) e.minecart().load = std::move(next);
        else e.boat().load = std::move(next);
        return entity_payload_fault(e) ? unsupported : done;
    }
    const auto gear = gear_of(slot);
    if (!gear) return refused;
    // An empty hand on a pig stays empty and counts as a successful write.
    if (e.kind == EntityKind::pig && slot == 98 && stack.empty()) return done;
    if (slot == 105)
        if (const auto takes = body_takes(e, stack, protocol); takes != done) return takes;
    if (*gear == 7) {
        if (!stack.empty() && name_of(stack) != "minecraft:saddle") return refused;
        if (protocol == 769 && !equine(e.kind)) return refused;
        if (llama_kind(e.kind)) return refused;
    }
    // Recorded: feet, legs and chest take only what is worn there, the head
    // and the hands anything. 1.21.4 has no body or saddle on most mobs.
    if (slot >= 100 && slot <= 102 && !stack.empty()) {
        const auto* worn = equipment::wearable(stack.item);
        if (!worn || equipment::inventory_slot(worn->slot, 0) != 8 - (slot - 100)) return refused;
    }
    if (e.undead_family()) {
        if (*gear >= 6) return protocol == 772 ? unsupported : refused;
        auto profile = e.undead().loadout.get();
        profile.equipment[*gear] = stack;
        if (!profile.compatible(protocol) || !e.undead().loadout.set(std::move(profile))) return unsupported;
    } else if (e.has_ground_body() && !e.spider_or_creeper()) {
        auto& profile = e.mob().edit_equipped().profile;
        profile.gear[*gear] = stack;
        if (protocol == 769 && *gear == 6 && stack.empty()) profile.drop[*gear] = 0.f;
    } else return unsupported;
    return entity_payload_fault(e) ? unsupported : done;
}

namespace operation {
Planned replace_item(RuleContext& ctx, const SetActorItem& op) {
    std::vector<BoundActor> changed;
    bool lacking{};
    for (const auto& target : op.targets) {
        const CommandActorLevel scope(ctx, target.level);
        const auto* body = find_body(ctx, target);
        if (!body) return refused(OperationFault::missing);
        auto copy = *body;
        auto result = set_actor_item(copy, op.slot, op.stack, ctx.bundle().protocol);
        if (result == SlotChange::done && admission(ctx, copy) != OperationFault::none) result = SlotChange::unsupported;
        if (result == SlotChange::done) changed.push_back(target);
        lacking |= result == SlotChange::unsupported;
    }
    // Nobody changes when Circuit cannot do it for somebody.
    if (lacking || changed.empty()) return refused(lacking ? OperationFault::unsupported : OperationFault::unchanged);
    const auto count = static_cast<std::int32_t>(changed.size());
    Plan plan{true, count, {0, {double(count)}}, op.targets.size()};
    plan.apply = [&ctx, changed, slot = op.slot, stack = op.stack] {
        for (const auto& target : changed) {
            const CommandActorLevel scope(ctx, target.level);
            (void)set_actor_item(*ctx.entity(target.id), slot, stack, ctx.bundle().protocol);
        }
    };
    return plan;
}
} // namespace operation
} // namespace circuit::gameplay
