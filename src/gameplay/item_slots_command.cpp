// SPDX-License-Identifier: AGPL-3.0-only
#include "world_operation.hpp"
#include <circuit/gameplay/actor_items.hpp>
#include <circuit/gameplay/equipment.hpp>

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
} // namespace

std::optional<ItemStack> actor_item(const Entity& e, int slot) {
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
    if (!gear) return slot >= 300 ? unsupported : refused;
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
        e.mob().edit_equipped().profile.gear[*gear] = stack;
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
        const auto result = set_actor_item(copy, op.slot, op.stack, ctx.bundle().protocol);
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
