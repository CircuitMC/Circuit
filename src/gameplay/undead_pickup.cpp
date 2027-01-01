// SPDX-License-Identifier: AGPL-3.0-only
#include "undead_pickup.hpp"
#include "internal.hpp"
#include "mount.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/equipment.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <algorithm>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::ItemStack;
constexpr unsigned main_hand = 0;

// The slot an item goes to first: armor and heads where they are worn, a shield in the off hand.
unsigned home_slot(const ItemStack& stack) {
    if (stack.item == items::shield) return static_cast<unsigned>(equipment::Slot::offhand);
    const auto* worn = equipment::wearable(stack.item);
    return worn ? static_cast<unsigned>(worn->slot) : main_hand;
}

bool refuses(EntityKind kind, std::uint16_t item, std::int32_t protocol) {
    // 1.21.8 has slots of their own for a saddle and for what an animal wears.
    if (item == items::saddle || horse_armor(item) > 0 || item == items::wolf_armor || mounts::carpet(item) || mounts::harness(item))
        return protocol == 772;
    if (item == items::glow_ink_sac) return kind != EntityKind::zombified_piglin && skeleton_species(kind) == contracts::SkeletonSpecies::none;
    return kind == EntityKind::wither_skeleton && (item == items::bow || item == items::crossbow);
}

bool favorite(EntityKind kind, std::uint16_t item) {
    return kind == EntityKind::drowned ? item == items::trident :
           skeleton_species(kind) != contracts::SkeletonSpecies::none && kind != EntityKind::wither_skeleton && item == items::bow;
}

// What it gives in that slot, added up.
double worth(const ItemStack& stack, unsigned slot) {
    if (stack.empty()) return 0.;
    if (slot <= 1) {
        const auto weapon = equipment::weapon(stack.item);
        return weapon ? static_cast<double>(weapon->damage) + static_cast<double>(weapon->speed) : 0.;
    }
    const auto* worn = equipment::wearable(stack.item);
    return worn && static_cast<unsigned>(worn->slot) == slot ?
        static_cast<double>(worn->armor) + static_cast<double>(worn->toughness) + worn->knockback_resistance : 0.;
}
} // namespace

// creatures/gear_choice: 16 by 33 weapons, 10 helmets and 9 states of a sword, a
// chestplate and a bow against each other. Of two items that give the same,
// the one with more enchantments wins, then the less damaged, then a named one.
bool prefers_gear(const RuleContext& ctx, EntityKind kind, unsigned slot, const ItemStack& offered, const ItemStack& held) {
    if (held.empty()) return true;
    if (slot == main_hand && favorite(kind, offered.item) != favorite(kind, held.item)) return favorite(kind, offered.item);
    constexpr double close = 1e-5; // the sums of floats such as 5 - 3.4 and 4 - 2.4
    const auto difference = worth(offered, slot) - worth(held, slot);
    if (std::abs(difference) > close) return difference > 0.;
    const auto* data = ctx.data();
    const auto enchanted = [&](const ItemStack& stack) -> std::size_t {
        return data && data->enchantments_of ? data->enchantments_of(stack.components, false).size() : 0;
    };
    if (const auto a = enchanted(offered), b = enchanted(held); a != b) return a > b;
    if (offered.damage != held.damage) return offered.damage < held.damage;
    const auto named = [](const ItemStack& stack) { return std::ranges::contains(stack.components.added(), AnimalName::custom_name, &contracts::ComponentPatch::Added::type); };
    return named(offered) && !named(held);
}

// Within a turn, also without a mind; a whole stack goes to a hand.
void gather_gear(RuleContext& ctx, EntityId id) {
    const auto* body = ctx.peek_entity(id);
    if (!body || !body->undead_family() || !body->undead().can_pick_up_loot || !body->undead().health ||
        ctx.bundle().rules->id != contracts::portal_rules || !ctx.game_rule("mobGriefing")) return;
    for (const auto source : entities_intersecting(ctx, entity_box(*body).inflate(1., 0., 1.))) {
        const auto* entity = ctx.peek_entity(source);
        if (!entity || entity->kind != EntityKind::item || entity->item().pickup_delay || entity->item().stack.empty()) continue;
        body = ctx.peek_entity(id);
        const auto offered = entity->item().stack;
        if (refuses(body->kind, offered.item, ctx.bundle().protocol)) continue;
        auto profile = body->undead().loadout.get();
        auto slot = home_slot(offered);
        if (!prefers_gear(ctx, body->kind, slot, offered, profile.equipment[slot])) {
            // A piece that it would not wear still fills an empty hand.
            if (slot < 2 || !profile.equipment[main_hand].empty()) continue;
            slot = main_hand;
        }
        auto old = std::exchange(profile.equipment[slot], offered);
        if (slot > 1) profile.equipment[slot].count = 1;
        const auto taken = profile.equipment[slot].count;
        // What it was born with seldom falls. What it picked up always does.
        if (!old.empty()) {
            auto random = own_random(*body);
            if (std::max(random.next_float() - .1f, 0.f) >= profile.drop_chances[slot]) old = {};
            keep_random(*ctx.entity(id), random);
        }
        if (!old.empty() && !ctx.can_spawn_linked(1)) return;
        profile.drop_chances[slot] = 2.f;
        auto& active = *ctx.entity(id);
        if (!active.undead().loadout.set(std::move(profile))) throw std::logic_error("invalid found gear");
        active.undead().persistent = true;
        if (!old.empty()) {
            auto random = own_random(active);
            const auto feet = active.position;
            const double dx = random.next_double() * .2 - .1, dz = random.next_double() * .2 - .1;
            keep_random(active, random);
            spawn_dropped(ctx, contracts::block_of(feet), feet, {dx, .2, dz}, std::move(old), 10);
        }
        const auto pos = contracts::block_of(ctx.peek_entity(source)->position);
        ctx.record(TraceKind::mob_collect, pos, source.value, id.value, static_cast<std::uint64_t>(taken));
        if (taken == offered.count) {
            ctx.record(TraceKind::entity_removed, pos, source.value, std::to_underlying(RemovalReason::picked_up));
            ctx.remove_entity(source);
        } else {
            auto& rest = ctx.entity(source)->item().stack;
            rest.count -= taken;
            ctx.record(TraceKind::entity_stack_changed, pos, source.value, pack_stack(offered), pack_stack(rest));
        }
    }
}

} // namespace circuit::gameplay::detail
