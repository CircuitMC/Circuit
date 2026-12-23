// SPDX-License-Identifier: AGPL-3.0-only
#include "boat.hpp"
#include "cart.hpp"
#include <circuit/gameplay/bonus_chest.hpp>
#include <algorithm>

namespace circuit::gameplay::detail::boats {
using contracts::ErrorCode;

bool from_item(Entity& body, const ItemStack& stack, int protocol) {
    const auto it = std::ranges::find(hull_items, stack.item);
    if (body.kind != EntityKind::boat || it == hull_items.end()) return false;
    auto name = cart::display_name(stack, protocol);
    if (!name) return false;
    auto& hull = body.boat();
    const auto index = static_cast<std::size_t>(it - hull_items.begin());
    hull.variant = static_cast<std::uint8_t>(index % boat_types.size());
    const bool chest = index >= boat_types.size();
    if (!chest && name->empty()) return true;
    CartData cargo;
    cargo.type = chest ? CartType::chest : CartType::passenger;
    cargo.name = std::move(*name);
    cargo.slots.resize(CartData::capacity(cargo.type));
    if (!cargo.valid()) return false;
    hull.load = CartRecord(std::move(cargo));
    return true;
}

Plan summon(RuleContext& ctx, const contracts::SummonEntity& c) {
    if (ctx.bundle().rules->id != contracts::portal_rules || !c.boat || !c.boat->valid(c.type) ||
        c.cart || c.dragon || c.ominous_item || c.crystal || c.projectile ||
        c.fuse != 80 || c.fire || c.value || c.count != 1 || c.age)
        return std::unexpected(ErrorCode::invalid_argument);
    const auto& spec = *c.boat;
    Entity actor{EntityKind::boat};
    actor.position = c.position;
    actor.velocity = c.velocity;
    actor.on_ground = spec.on_ground;
    auto& hull = actor.boat();
    const auto& ids = spec.slots.empty() ? boat_types : chest_boat_types;
    hull.variant = static_cast<std::uint8_t>(std::ranges::find(ids, c.type) - ids.begin());
    hull.yaw = spec.yaw;
    hull.fittings = {spec.pitch, spec.invulnerable, spec.silent, spec.glowing, spec.no_gravity,
                     spec.name_visible, ctx.bundle().protocol == 769};
    if (!spec.name.empty() || !spec.slots.empty()) {
        CartData cargo{.type = spec.slots.empty() ? CartType::passenger : CartType::chest};
        cargo.name = spec.name;
        cargo.slots = spec.slots;
        if (const auto& loot = spec.loot) {
            cargo.loot = {DeferredLoot::Table::named, loot->seed, loot->table};
            if (!can_open_vehicle(ctx.data(), cargo.loot)) return std::unexpected(ErrorCode::invalid_argument);
        }
        if (!cargo.valid()) return std::unexpected(ErrorCode::invalid_argument);
        hull.load = CartRecord(std::move(cargo));
    }
    if (!actor.supports_cart(ctx.bundle())) return std::unexpected(ErrorCode::invalid_argument);
    if (!ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, actor] { record_spawn(ctx, ctx.spawn_entity(actor), actor); };
}
} // namespace circuit::gameplay::detail::boats
