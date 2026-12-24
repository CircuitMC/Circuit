// SPDX-License-Identifier: AGPL-3.0-only
#include "village_command.hpp"
#include "village_trade.hpp"
#include "internal.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/merchant.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace circuit::gameplay::merchant {
std::int32_t adjustment(const contracts::MerchantOffer& offer, int standing, unsigned hero) noexcept {
    // A hero saves at least one unit. Compute the observed 30% base
    // plus 6.25 percentage points per amplifier before demand is added.
    const auto percent = hero ? 24 + 5 * (std::min(hero, 256u) - 1) : 0u;
    const auto gift = hero ? std::max(1u, offer.buy.count * percent / 80u) : 0u;
    const auto adjusted = offer.special_price - std::floor(double(standing) * offer.price_multiplier) - gift;
    return static_cast<std::int32_t>(std::clamp(adjusted, double(INT32_MIN), double(INT32_MAX)));
}

namespace {
bool matches_cost(const ItemStack& stack, const ItemStack& cost) {
    if (stack.item != cost.item || (cost.damage && stack.damage != cost.damage)) return false;
    if (cost.components.empty()) return true;
    if (stack.components.protocol() != cost.components.protocol()) return false;
    const auto actual = stack.components.added();
    return std::ranges::all_of(cost.components.added(), [&](const auto& field) {
        return std::ranges::find(actual, field) != actual.end();
    });
}
bool accepts(const ItemStack& actual, const ItemStack& requested) {
    if (requested.empty()) return actual.empty();
    return actual.count >= requested.count && matches_cost(actual, requested);
}
} // namespace

std::optional<Exchange> exchange(const VillageState& v, const MerchantSession& m) {
    const auto& list = v.profile.offers;
    if (!m.open() || m.offer >= list.size()) return {};
    for (std::uint8_t first : {0, 1}) {
        const auto check = [&](std::size_t i) -> std::optional<Exchange> {
            const auto& quote = list[i];
            if (quote.uses >= quote.max_uses || !accepts(m.payment[1 - first], quote.second)) return {};
            auto cost = quote.buy;
            cost.count = static_cast<std::uint8_t>(detail::village::price(quote, m.standing, m.hero));
            if (!accepts(m.payment[first], cost)) return {};
            return Exchange{i, first, cost.count};
        };
        if (auto preferred = check(m.offer)) return preferred;
        if (!m.offer)
            for (std::size_t i = 1; i < list.size(); ++i)
                if (auto found = check(i)) return found;
    }
    return {};
}
} // namespace circuit::gameplay::merchant

namespace circuit::gameplay::detail {
namespace {
using contracts::PlayerMerchant;
using contracts::TraceKind;

void consume(ItemStack& slot, int count) {
    slot.count = static_cast<std::uint8_t>(slot.count - count);
    if (!slot.count) slot = {};
}

bool accepts_more(const ItemStack& slot, const ItemStack& add) {
    return slot.empty() || (slot.same_kind(add) && slot.count < items::max_stack(add));
}
void move(ItemStack& from, ItemStack& to, int limit = 127) {
    if (from.empty() || !accepts_more(to, from)) return;
    const int n = std::min({limit, int(from.count), items::max_stack(from) - int(to.count)});
    if (!n) return;
    if (to.empty()) {
        to = from;
        to.count = 0;
    }
    to.count += static_cast<std::uint8_t>(n);
    consume(from, n);
}

// Merchant window 3..29 is the main inventory, 30..38 the hotbar.
void inventory_move(PlayerInventory& inv, ItemStack& from, int begin, int end, bool reverse) {
    for (bool empty : {false, true})
        for (int i = 0; i < end - begin && !from.empty(); ++i) {
            auto& dest = inv.slots[reverse ? end - 1 - i : begin + i];
            if (dest.empty() == empty) move(from, dest);
        }
}

bool select(PlayerInventory& inv, const VillageState& state, std::uint8_t index) {
    if (index >= state.profile.offers.size()) return false;
    auto& session = inv.merchant.edit();
    for (auto& slot : session.payment) {
        inventory_move(inv, slot, 9, 45, true);
        if (!slot.empty()) return false;
    }
    session.offer = index;
    const auto& quote = state.profile.offers[index];
    for (unsigned k = 0; k < 2; ++k) {
        const auto& cost = k ? quote.second : quote.buy;
        if (cost.empty()) continue;
        auto& payment = session.payment[k];
        for (unsigned i = 9; i < 45; ++i) {
            auto& from = inv.slots[i];
            if (!merchant::matches_cost(from, cost)) continue;
            move(from, payment);
        }
    }
    return true;
}

std::uint8_t swap_slot(std::uint8_t button) {
    return button == 40 ? contracts::offhand_slot : static_cast<std::uint8_t>(contracts::hotbar_first + button);
}

bool deliver(PlayerInventory& inv, const PlayerMerchant& c, ItemStack sold) {
    if (c.mode == 4) return inv.cursor.empty();
    if (c.mode == 1) {
        // A partial sale never commits half the goods. Keep the previous
        // completed sales when a shift-click reaches the inventory limit.
        auto copy = inv.slots;
        inventory_move(inv, sold, 9, 45, true);
        if (sold.empty()) return true;
        inv.slots = std::move(copy);
        return false;
    }
    auto& dest = c.mode == 2 ? inv.slots[swap_slot(c.button)] : inv.cursor;
    if (!accepts_more(dest, sold) || dest.count + sold.count > items::max_stack(sold)) return false;
    move(sold, dest);
    return sold.empty();
}

struct Sales {
    std::vector<contracts::ItemStack> goods;
    std::vector<std::int32_t> rewards;
    unsigned orbs{};
};

void buy(Entity& seller, PlayerInventory& inv, const PlayerMerchant& c, Sales& sales) {
    auto& state = seller.edit_resident();
    auto& data = state.profile.data;
    auto& payment = inv.merchant.edit();
    std::optional<std::size_t> first;
    auto random = own_random(seller);
    do {
        const auto match = merchant::exchange(state, payment);
        if (!match || (first && *first != match->recipe)) break;
        auto& quote = state.profile.offers[match->recipe];
        if (!deliver(inv, c, quote.sell)) break;
        first = match->recipe;
        consume(payment.payment[match->first], match->quantity);
        if (!quote.second.empty()) consume(payment.payment[1 - match->first], quote.second.count);
        ++quote.uses;
        const bool resident = seller.kind == EntityKind::villager;
        if (resident) data.xp = static_cast<std::int32_t>(std::min<std::int64_t>(INT32_MAX, std::int64_t(data.xp) + quote.xp));
        sales.goods.push_back(quote.sell);
        auto reward = 3 + random.next_int(4);
        constexpr std::array threshold{0, 10, 70, 150, 250};
        if (resident && data.level < 5 && data.xp >= threshold[data.level]) {
            state.promotion = 40;
            reward += 5;
        }
        if (quote.reward) {
            sales.rewards.push_back(reward);
            while (reward) {
                reward -= reward >= 7 ? 7 : reward >= 3 ? 3 : 1;
                ++sales.orbs;
            }
        }
        if (resident) village::gossip(state, c.player, GossipType::trading, 2);
    } while (c.mode == 1 || (c.mode == 4 && c.button));
    if (first) keep_random(seller, random);
}
struct Toss {
    contracts::Vec3 position, velocity;
};

Toss release(const PlayerAvatar& player, bool sneaking) {
    constexpr auto radians = std::numbers::pi / 180.;
    const auto yaw = player.yaw * radians;
    const auto pitch = player.pitch * radians;
    const auto speed = .3 * std::cos(pitch);
    const auto at = player.position;
    return {{at.x, at.y + (sneaking ? .97 : 1.32), at.z},
            {-std::sin(yaw) * speed, .1 - std::sin(pitch) * .3, std::cos(yaw) * speed}};
}

bool available(RuleContext& ctx, const PlayerInventory& inv, const Entity* seller) {
    if (!inv.avatar || !seller || seller->returns || !seller->merchant_actor() ||
        !(seller->mob().health > 0.f) || seller->resident().age < 0 || seller->resident().sleeping ||
        inv.merchant.read().offer >= seller->resident().profile.offers.size()) return false;
    const auto& buyer = *inv.avatar;
    if (buyer.game_mode == 3 || buyer.living.dead || buyer.living.health <= 0.f || buyer.awaiting_credits ||
        buyer.sleeping_at || buyer.dimension != ctx.dimension()) return false;
    const auto a = buyer.position, b = seller->position;
    const double x = a.x-b.x, y = a.y-b.y, z = a.z-b.z;
    return x*x + y*y + z*z <= 64. && ctx.chunk_generation(contracts::chunk_of(contracts::block_of(b)));
}
} // namespace

void check_merchant(RuleContext& ctx, const PlayerInventory& inv, bool departure) {
    const auto id = inv.merchant.read().target;
    if (!id.value || !inv.avatar || inv.avatar->dimension != ctx.dimension()) return;
    if (!departure && available(ctx, inv, ctx.peek_entity(id))) return;
    const auto toss = release(*inv.avatar, false);
    plan_close(ctx, {inv.player, toss.position, toss.velocity, departure || inv.avatar->living.dead}).value()();
}

VillagePlan plan_merchant(RuleContext& ctx, const PlayerMerchant& c) {
    using contracts::ErrorCode;
    if (!c.valid() || ctx.bundle().rules->id != contracts::portal_rules)
        return std::unexpected(ErrorCode::invalid_argument);
    const auto* inv = ctx.peek_player(c.player);
    if (!inv || !inv->avatar || inv->merchant.read().target != c.target)
        return std::unexpected(ErrorCode::not_usable);
    const auto& avatar = *inv->avatar;
    if (avatar.dimension != ctx.dimension()) return std::unexpected(ErrorCode::not_usable);
    const auto toss = release(avatar, c.sneaking);
    if (c.action == PlayerMerchant::Action::close)
        return plan_close(ctx, {c.player, toss.position, toss.velocity, avatar.living.dead});
    const auto* actor = ctx.peek_entity(c.target);
    const auto presence = ctx.presence_of(c.player);
    if (!presence || presence->spectator || avatar.position != presence->position || !available(ctx, *inv, actor))
        return std::unexpected(ErrorCode::not_usable);

    const bool was_ready = merchant::exchange(actor->resident(), inv->merchant.read()).has_value();
    if (c.action == PlayerMerchant::Action::click &&
        (c.slot != 2 || inv->drag_stage || c.mode == 3 || c.mode == 5 || c.mode == 6)) {
        if (c.mode == 3 && avatar.game_mode != 1) return std::unexpected(ErrorCode::not_usable);
        const contracts::ContainerClick click{c.player, {}, c.slot, c.button, c.mode, avatar.game_mode == 1,
                                              toss.position, toss.velocity, c.bundle_index};
        auto apply = plan_click(ctx, click, c.target);
        if (!apply) return std::unexpected(apply.error());
        return [&ctx, c, was_ready, commit = std::move(*apply)] {
            commit();
            const auto& actor = *ctx.peek_entity(c.target);
            const bool ready = merchant::exchange(actor.resident(), ctx.player(c.player).merchant.read()).has_value();
            ctx.record(TraceKind::merchant_slots, contracts::block_of(actor.position), c.player.hi, c.player.lo, c.target.value);
            if (ready != was_ready && !actor.mob().silent)
                projectile_sound(ctx, TraceKind::villager_talk, c.target, actor.position, ready ? 1.f : -1.f);
        };
    }

    auto next = *inv;
    auto seller = *actor;
    Sales sales;
    if (c.action == PlayerMerchant::Action::select) {
        if (!select(next, actor->resident(), c.offer)) return std::unexpected(ErrorCode::not_usable);
    } else buy(seller, next, c, sales);
    const auto slots = sales.orbs + (c.mode == 4 ? sales.goods.size() : 0);
    if (slots && !ctx.can_spawn_linked(slots)) return std::unexpected(ErrorCode::not_usable);
    if (!next.valid_merchant(ctx.bundle()) || entity_payload_fault(seller))
        return std::unexpected(ErrorCode::invalid_argument);
    const bool ready = merchant::exchange(seller.resident(), next.merchant.read()).has_value();
    return [&ctx, c, toss, seller = std::move(seller), next = std::move(next), sales = std::move(sales), was_ready, ready] {
        auto& customer = ctx.player(c.player);
        const auto position = seller.position;
        const auto cell = contracts::block_of(position);
        *ctx.entity(c.target) = seller;
        customer.merchant = next.merchant;
        for (std::uint8_t i = 9; i <= contracts::offhand_slot; ++i) {
            if (customer.slots[i] == next.slots[i]) continue;
            customer.slots[i] = next.slots[i];
            record_slot(ctx, customer, i);
        }
        if (customer.cursor != next.cursor) {
            customer.cursor = next.cursor;
            record_slot(ctx, customer, contracts::player_slots);
        }
        if (sales.goods.empty()) {
            ctx.record(TraceKind::merchant_slots, cell, c.player.hi, c.player.lo, c.target.value);
            if (was_ready != ready && !seller.mob().silent)
                projectile_sound(ctx, TraceKind::villager_talk, c.target, position, ready ? 1.f : -1.f);
        }
        for (const auto& sold : sales.goods) {
            if (c.mode == 4)
                spawn_dropped(ctx, contracts::block_of(toss.position), toss.position, toss.velocity, sold, 40, c.player);
            ctx.record(TraceKind::merchant_trade, cell, c.player.hi, c.player.lo, c.target.value);
            statistics::award(ctx, customer, "minecraft:traded_with_villager");
            ctx.credit(c.player, {.trigger = "minecraft:villager_trade", .type = seller.kind == EntityKind::villager ? "minecraft:villager" : "minecraft:wandering_trader",
                                  .at = cell, .stack = sold, .target = position});
        }
        for (int reward : sales.rewards) award_experience(ctx, {position.x, position.y + .5, position.z}, reward);
    };
}

} // namespace circuit::gameplay::detail
