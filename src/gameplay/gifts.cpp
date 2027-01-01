// SPDX-License-Identifier: AGPL-3.0-only
#include "nether_mobs.hpp"
#include "gifts.hpp"
#include "internal.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <stdexcept>

namespace circuit::gameplay::detail::gifts {
using namespace contracts;

void drop(RuleContext& ctx, const Entity& sender, ItemStack stack, Vec3 velocity, double offset) {
    if (stack.empty()) return;
    Entity result;
    result.position = sender.position;
    result.position.y += ground_body(sender).eyes - offset;
    result.velocity = velocity;
    auto& item = result.item();
    item.stack = std::move(stack);
    item.pickup_delay = 10;
    item.fire = ctx.bundle().protocol == 769 ? -1 : 0;
    if (sender.uuid != entity::Uuid{} && !result.set_item_thrower(sender.uuid))
        throw std::logic_error("invalid mob gift");
    record_spawn(ctx, ctx.spawn_entity(result), result);
}

namespace {
void consume(RuleContext& ctx, PlayerKey key, std::uint8_t slot, bool creative) {
    if (creative) return;
    auto& inv = ctx.player(key);
    if (!--inv.slots[slot].count) inv.slots[slot] = {};
    record_slot(ctx, inv, slot);
}

void duplicate(RuleContext& ctx, Entity& actor) {
    const auto id = actor.id;
    const auto pos = actor.position;
    const bool quiet = actor.mob().silent;
    Entity copy{EntityKind::allay};
    copy.position = pos;
    copy.mob().persistent = true;
    auto& gear = copy.mob().edit_equipped().profile;
    for (unsigned i = 0; i < 6; ++i) gear.drop[i] = .085f;
    for (auto* body : {&actor, &copy}) {
        auto& a = std::get<AllayData>(body->mob().edit_equipped().profile.data);
        a.can_duplicate = false;
        a.duplication = 6000;
    }
    const auto fresh = ctx.spawn_entity(copy);
    record_spawn(ctx, fresh, copy);
    ctx.record(TraceKind::allay_copy, block_of(pos), id.value, fresh.value, quiet);
}
} // namespace

Result<std::function<void()>> exchange(RuleContext& ctx, const PlayerUseAnimal& c, const Entity& target,
                                       std::uint8_t slot, ItemStack hand, bool creative) {
    const auto& state = target.mob().equipped();
    const auto& profile = state.profile;
    if (target.kind == EntityKind::piglin) {
        if (hand.item != items::gold_ingot || profile.young() || state.refuse || state.admire ||
            profile.gear[1].item == items::gold_ingot || (!profile.gear[1].empty() && !ctx.can_spawn_linked(1)))
            return std::unexpected(ErrorCode::not_usable);
        return [&ctx, c, slot, hand, creative] {
            consume(ctx, c.player, slot, creative);
            auto& actor = *ctx.entity(c.target);
            auto& a = actor.mob().edit_equipped();
            auto& off = a.profile.gear[1];
            const auto previous = off;
            off = hand;
            off.count = 1;
            a.profile.drop[1] = 2.f;
            a.admire = 120;
            nether::clear(actor);
            drop(ctx, actor, previous);
        };
    }
    if (target.kind != EntityKind::allay) return std::unexpected(ErrorCode::not_usable);
    if (hand.item == items::amethyst_shard && state.dancing && std::get<AllayData>(profile.data).can_duplicate)
        return [&ctx, c, slot, creative] {
            consume(ctx, c.player, slot, creative);
            duplicate(ctx, *ctx.entity(c.target));
        };
    if (!hand.empty() && profile.gear[0].empty())
        return [&ctx, c, slot, hand, creative] {
            consume(ctx, c.player, slot, creative);
            auto& p = ctx.entity(c.target)->mob().edit_equipped().profile;
            p.gear[0] = hand;
            p.gear[0].count = 1;
            auto& y = std::get<AllayData>(p.data);
            y.liked_player = c.player;
            p.pickup = !y.pickup_delay;
        };
    if (hand.empty() && !c.hand && !profile.gear[0].empty())
        return [&ctx, c, slot] {
            auto& actor = *ctx.entity(c.target);
            auto& p = actor.mob().edit_equipped().profile;
            const auto sample = p.gear[0];
            p.gear[0] = {};
            p.pickup = false;
            std::get<AllayData>(p.data).liked_player = {};
            const auto cargo = p.inventory.empty() ? ItemStack{} : p.inventory.front();
            p.inventory.clear();
            auto& inv = ctx.player(c.player);
            const auto rest = add_to_player(ctx, inv, sample, slot);
            drop(ctx, actor, cargo);
            if (!rest.empty()) drop(ctx, *ctx.peek_entity(c.target), rest);
        };
    return std::unexpected(ErrorCode::not_usable);
}
} // namespace circuit::gameplay::detail::gifts
