// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/gameplay/items.hpp>

namespace circuit::gameplay::detail::cart {

[[nodiscard]] inline bool inventory(const Entity& e) noexcept {
    return (e.kind == EntityKind::minecart || e.kind == EntityKind::boat) &&
           CartData::capacity(e.vehicle_load().type());
}
[[nodiscard]] inline bool item(std::uint16_t kind) {
    return kind == items::hopper_minecart || kind == items::chest_minecart || kind == items::minecart ||
           kind == items::furnace_minecart || kind == items::tnt_minecart || kind == items::command_block_minecart;
}
[[nodiscard]] std::optional<contracts::ComponentPatch> display_name(const ItemStack&, int protocol);
[[nodiscard]] bool from_item(Entity&, const ItemStack&, int protocol);
[[nodiscard]] contracts::Result<std::function<void()>> open(RuleContext&, contracts::PlayerKey, EntityId);
[[nodiscard]] CartRecord unseal(RuleContext&, const Entity&);
[[nodiscard]] bool accessible(RuleContext&, contracts::PlayerKey, EntityId, bool opening, bool creative = false,
                              bool furnace = false);
[[nodiscard]] contracts::Result<std::function<void()>> stoke(RuleContext&, const contracts::PlayerCart&);
[[nodiscard]] contracts::Result<std::function<void()>> summon(RuleContext&, const contracts::SummonEntity&);
[[nodiscard]] contracts::Result<std::function<void()>> place(RuleContext&, const contracts::PlayerUse&, const ItemStack&);
[[nodiscard]] std::uint8_t fullness(const CartData&);
[[nodiscard]] std::int32_t detector(RuleContext&, BlockPos);
[[nodiscard]] std::optional<bool> accept(RuleContext&, BlockPos, const ItemStack&);
void collect(RuleContext&, const Entity&);
[[nodiscard]] unsigned break_capacity(RuleContext&, const Entity&, bool keep_cart);
[[nodiscard]] bool can_break(RuleContext&, const Entity&, bool keep_cart);
void destroy(RuleContext&, const Entity&, bool keep_cart, RemovalReason);

[[nodiscard]] bool fast_explosive(const Entity&) noexcept;
void prime_after_hit(RuleContext&, Entity&, CartData);
void turn_explosive(RuleContext&, EntityId, bool activated, bool collided, double fall);
void blast(RuleContext&, const Entity& source, float power, contracts::PlayerKey owner, EntityId initiator);
enum class Impact { ordinary, fire, explosion };
bool damage(RuleContext&, EntityId, float amount, Impact, const Entity* projectile = nullptr);

inline void changed(RuleContext& ctx, EntityId id, BlockPos cell, std::size_t index,
                    const ItemStack& before, const ItemStack& after) {
    const auto* body = ctx.peek_entity(id);
    const auto kind = body && body->kind == EntityKind::boat ? TraceKind::boat_slot_changed :
                                                             TraceKind::cart_slot_changed;
    ctx.record(kind, cell, id.value,
               (static_cast<std::uint64_t>(index) << 48) | contracts::pack_stack(before),
               contracts::pack_stack(after));
}

} // namespace circuit::gameplay::detail::cart
