// SPDX-License-Identifier: AGPL-3.0-only
#include "armor_reply.hpp"
#include "item_wear.hpp"
#include "animal_melee.hpp"
#include "player_internal.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace circuit::gameplay::detail::armor_reply {
namespace {
void wear_piece(RuleContext& ctx, EntityId id, std::size_t slot, const contracts::ItemStack& original, int cost) {
    const auto points = player::wear(ctx, original, cost);
    if (!points) return;
    auto* body = ctx.entity(id);
    if (!body) return;
    if (body->undead_family()) {
        auto& loadout = body->undead().loadout;
        auto profile = loadout.get();
        auto& stack = profile.equipment[slot];
        if (stack == original && item_wear::apply(stack, points) && !loadout.set(std::move(profile)))
            throw std::logic_error("invalid reflected armor wear");
    } else {
        auto& profile = body->mob().edit_equipped().profile;
        auto& stack = profile.gear[slot];
        if (stack == original && item_wear::apply(stack, points) && stack.empty())
            profile.drop[slot] = 0.f;
    }
}
} // namespace

void on_melee(RuleContext& ctx, const Entity& wearer, contracts::PlayerKey attacker, bool smash) {
    const auto* data = ctx.data();
    if (!data || !data->enchantments_of || (!wearer.undead_family() && !equipped_kind(wearer.kind))) return;
    using namespace enchantments;
    const std::function<float()> random = [&] { return ctx.random_float(); };
    DamageContext test{smash ? "minecraft:mace_smash" : "minecraft:player_attack", true,
                       entity_kind_name(wearer.kind), "minecraft:player", "minecraft:player", 0, &random};
    // Read the committed hit's snapshot even on a lethal strike. A reply
    // can kill the attacker, consume a totem or break this exact piece.
    for (std::size_t i = 0; i < equipment::slot_count; ++i) {
        const auto& stack = wearer.undead_family() ? wearer.undead().loadout.get().equipment[i] :
                                                   wearer.mob().equipped().profile.gear[i];
        if (stack.empty() || stack.components.empty()) continue;
        for (const auto& [id, level] : data->enchantments_of(stack.components, false)) {
            const auto it = data->enchantment_effects.find(id);
            if (it == data->enchantment_effects.end() || !(it->second.slots & slot_bit(static_cast<equipment::Slot>(i)))) continue;
            test.level = level;
            for (const auto& post : it->second.post_attack) {
                if (post.enchanted != Party::victim || post.affected != Party::attacker ||
                    (post.requirement && !post.requirement->matches(test))) continue;
                for (const auto& step : post.effects) {
                    const auto low = step.a.at(level);
                    if (step.kind == EntityEffect::Kind::damage && step.damage_type == "minecraft:thorns") {
                        const auto points = low + random() * (step.b.at(level) - low);
                        if (points > 0 && std::isfinite(points)) damage(ctx, wearer, attacker, points);
                    } else if (step.kind == EntityEffect::Kind::wear && low >= 1.f) {
                        wear_piece(ctx, wearer.id, i, stack, static_cast<int>(std::min(low, 65535.f)));
                    }
                }
            }
        }
    }
}
// A body can be removed or its storage moved by the drops of a
// preceding response. Resolve its identity again before each effect.
void on_player(RuleContext& ctx, PlayerInventory& inv, EntityId attacker) {
    const auto* first = ctx.peek_entity(attacker);
    if (!first || !inv.avatar || !ctx.data() || !animal::melee_candidate(*first, ctx.bundle(), ctx.dimension())) return;
    const auto kind = entity_kind_name(first->kind);
    using namespace enchantments;
    const std::function<float()> random = [&] { return ctx.random_float(); };
    DamageContext test{"minecraft:mob_attack", true, "minecraft:player", kind, kind, 0, &random};
    const auto& avatar = *inv.avatar;
    player::enchanted(ctx.data(), inv, avatar, [&](std::size_t index, const Effects& effects, int level) {
        test.level = level;
        for (const auto& event : effects.post_attack) {
            if (event.enchanted != Party::victim || event.affected != Party::attacker ||
                (event.requirement && !event.requirement->matches(test))) continue;
            for (const auto& step : event.effects) {
                const auto low = step.a.at(level);
                if (step.kind == EntityEffect::Kind::damage && step.damage_type == "minecraft:thorns") {
                    const auto* body = ctx.peek_entity(attacker);
                    if (!body || !animal::melee_candidate(*body, ctx.bundle(), ctx.dimension())) continue;
                    animal::Melee blow{low + random() * (step.b.at(level) - low), 0.f, 0};
                    blow.bonus.reflected = true;
                    (void)animal::strike_animals(ctx, inv, *body, attacker.value, blow);
                } else if (step.kind == EntityEffect::Kind::wear && low >= 1.f) {
                    const auto slot = equipment::inventory_slot(static_cast<equipment::Slot>(index), avatar.held);
                    player::damage_slot(ctx, inv, slot, static_cast<int>(std::min(low, 65535.f)));
                }
            }
        }
    });
}

} // namespace circuit::gameplay::detail::armor_reply
