// SPDX-License-Identifier: AGPL-3.0-only
#include "cat.hpp"
#include "criteria.hpp"
#include "internal.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/wool.hpp>
#include <algorithm>
#include <limits>

namespace circuit::gameplay::detail {

contracts::Result<std::function<void()>> care_for_cat(RuleContext& ctx, contracts::PlayerKey player,
                                                       const Entity& actor, std::uint8_t slot,
                                                       const contracts::ItemStack& held, bool creative) {
    using contracts::ErrorCode;
    const bool food = held.item == items::cod || held.item == items::salmon;
    const auto color = wool::dye_color(held.item);
    Entity next = actor;
    auto& mob = next.mob();
    auto& cat = mob.edit_cat();
    auto& p = cat.profile;
    const bool owner = p.owner && *p.owner == player;
    bool eat = false, dye = false;
    unsigned status{};
    if (food && !p.owner) {
        // Even an unsuccessful attempt makes the cat persistent.
        eat = mob.persistent = true;
        auto random = own_random(next);
        if (random.next_int(3) == 0) {
            status = 7;
            p.owner = player;
            p.sitting = true;
            mob.victim = {};
            cat.flee_ticks = 0;
        } else status = 6;
        keep_random(next, random);
    } else if (food && owner && mob.health < actor.maximum_health()) {
        eat = true;
        int nutrition = 2;
        if (!held.components.empty()) {
            const auto* game = ctx.data();
            if (!game || !game->consumption_of) return std::unexpected(ErrorCode::unsupported);
            const auto meal = game->consumption_of(held);
            if (!meal || !meal->food || meal->nutrition < 0) return std::unexpected(ErrorCode::unsupported);
            nutrition = meal->nutrition;
        }
        mob.health = std::min(actor.maximum_health(), mob.health + static_cast<float>(nutrition));
    } else if (food && p.age < 0) {
        // Only whole seconds of growth are credited. Feeding at -11995
        // ticks yielded 1180 ForcedAge ticks in both captures.
        const auto delta = (-static_cast<std::int64_t>(p.age) / 200) * 20;
        if (delta > std::numeric_limits<std::int32_t>::max() - p.forced_age)
            return std::unexpected(ErrorCode::not_usable);
        p.age += static_cast<std::int32_t>(delta);
        p.forced_age += static_cast<std::int32_t>(delta);
        eat = true;
    } else if (food && !p.age && !p.in_love) {
        p.in_love = 600;
        p.love_cause = player;
        status = 18;
        eat = true;
    } else if (owner && color) {
        // Matching dye still counts as an interaction with the full stack.
        dye = *color != p.collar;
        p.collar = *color;
    } else if (owner) {
        // The command changes the order. The next running AI turn
        // chooses the sitting pose, so a frozen pet does not jump frames.
        p.sitting = !p.sitting;
        mob.victim = {};
        cat.courtship = 0;
        cat.mate = {};
    } else return std::unexpected(ErrorCode::not_usable);

    if (entity_payload_fault(next)) return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, player, slot, next = std::move(next), status, eat, dye, creative] {
        *ctx.entity(next.id) = next;
        if (status) ctx.record(TraceKind::cat_status, contracts::block_of(next.position), next.id.value, status);
        if (status == 7) ctx.credit(player, criteria::about("minecraft:tame_animal", next));
        if (eat && !next.mob().silent)
            projectile_sound(ctx, TraceKind::cat_eat, next.id, next.position, 1.f);
        if (creative || (!eat && !dye)) return;
        auto& inventory = ctx.player(player);
        auto& stack = inventory.slots[slot];
        if (!--stack.count) stack = {};
        record_slot(ctx, inventory, slot);
    };
}

} // namespace circuit::gameplay::detail
