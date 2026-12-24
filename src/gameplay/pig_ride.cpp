// SPDX-License-Identifier: AGPL-3.0-only
#include "mount.hpp"
#include "internal.hpp"
#include "criteria.hpp"
#include "item_wear.hpp"
#include <circuit/gameplay/survival.hpp>
#include <bit>

namespace circuit::gameplay::detail::mounts {
using namespace contracts;

namespace {
constexpr auto control(EntityKind kind) {
    return kind == EntityKind::strider ? items::warped_fungus_on_a_stick : items::carrot_on_a_stick;
}
} // namespace

bool steered(RuleContext& ctx, const Entity& e) {
    if (!rod_mount(e.kind)) return false;
    const auto key = passengers(e)[0];
    if (key == PlayerKey{} || equipped(e, 0).empty()) return false;
    const auto* inv = ctx.peek_player(key);
    if (!inv || !inv->avatar || inv->avatar->vehicle != e.id) return false;
    return inv->slots[hotbar_first + inv->avatar->held].item == control(e.kind) ||
           inv->slots[offhand_slot].item == control(e.kind);
}

Plan boost(RuleContext& ctx, const PlayerMount& c, bool creative) {
    const auto& inv = *ctx.peek_player(c.player);
    const auto& e = *ctx.peek_entity(c.target);
    const std::uint8_t slot = c.data ? offhand_slot : hotbar_first + inv.avatar->held;
    const auto hand = inv.slots[slot];
    const bool pig = e.kind == EntityKind::pig;
    if (hand.item != control(e.kind) || !item_wear::fits(hand, ctx.bundle().protocol) ||
        (pig ? e.animal().pig.read().remaining : e.mob().equipped().remaining))
        return std::unexpected(ErrorCode::not_usable);
    auto rng = own_random(e);
    const auto ticks = static_cast<std::uint16_t>(140 + rng.next_int(841));
    auto rod = hand;
    if (!creative && item_wear::limit(rod)) {
        for (int i = 0; i < (pig ? 7 : 1) && !rod.empty(); ++i)
            if (!spares_durability(rod, ctx.data(), std::bit_cast<std::uint64_t>(rng.next_long())))
                item_wear::one(rod);
        if (rod.empty()) {
            // The replacement keeps the rod's name and other component
            // changes. Its damage counter starts at zero.
            rod = hand;
            if (!items::set_damage(rod, 0)) return std::unexpected(ErrorCode::not_usable);
            rod.item = items::fishing_rod;
            if (!item_wear::fits(rod, ctx.bundle().protocol)) return std::unexpected(ErrorCode::not_usable);
        }
    }
    return [&ctx, c, ticks, slot, hand, rod, rng] {
        auto& body = *ctx.entity(c.target);
        const auto start = [ticks](auto& ride) { ride.remaining = ride.boost = ticks; };
        if (body.kind == EntityKind::pig) start(body.animal().pig.edit());
        else start(body.mob().edit_equipped());
        keep_random(body, rng);
        ctx.record(body.kind == EntityKind::pig ? TraceKind::pig_boost : TraceKind::strider_boost,
                    block_of(body.position), body.id.value, ticks, slot);
        if (rod != hand) {
            auto& inventory = ctx.player(c.player);
            criteria::worn(ctx, c.player, hand, rod);
            inventory.slots[slot] = rod;
            record_slot(ctx, inventory, slot);
            if (rod.item == items::fishing_rod)
                ctx.record(TraceKind::player_bow_broken, block_of(inventory.avatar->position),
                           c.player.hi, c.player.lo, slot);
        }
    };
}
} // namespace circuit::gameplay::detail::mounts
