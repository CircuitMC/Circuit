// SPDX-License-Identifier: AGPL-3.0-only
#include "cart.hpp"
#include "fireball_actor.hpp"
#include <algorithm>
#include <bit>
#include <cmath>

namespace circuit::gameplay::detail::cart {
namespace {
double horizontal_squared(contracts::Vec3 v) { return v.x * v.x + v.z * v.z; }

void prime(RuleContext& ctx, Entity& cart, contracts::ExplosiveCart& bomb, bool hit) {
    if (bomb.fuse >= 0) return;
    if (tnt_explodes(ctx)) {
        bomb.fuse = 80;
        projectile_sound(ctx, TraceKind::cart_primed, cart.id, cart.position, 1.f);
    }
    if (hit) {
        // Damage sets a short fuse even with tntExplodes off in 772.
        // The activation event and the explosion remain suppressed.
        auto random = own_random(cart);
        const auto first = random.next_int(20);
        bomb.fuse = first + random.next_int(20);
        keep_random(cart, random);
    }
}

void explode_cart(RuleContext& ctx, Entity cart, double speed,
                  contracts::PlayerKey owner = {}, EntityId initiator = {}) {
    const auto& bomb = std::get<contracts::ExplosiveCart>(cart.minecart().load->device);
    if (tnt_explodes(ctx)) {
        auto random = own_random(cart);
        const auto extra = bomb.speed_factor * 1.5 * random.next_double() * std::min(speed, 5.);
        blast(ctx, cart, static_cast<float>(bomb.power + extra), owner, initiator);
    }
    const auto id = cart.id;
    ctx.record(TraceKind::entity_removed, contracts::block_of(cart.position), id.value,
               static_cast<std::uint64_t>(RemovalReason::exploded));
    ctx.remove_entity(id);
}
} // namespace

bool fast_explosive(const Entity& target) noexcept {
    return target.kind == EntityKind::minecart && target.minecart().load.type() == CartType::tnt &&
           horizontal_squared(target.velocity) >= .01;
}

void prime_after_hit(RuleContext& ctx, Entity& target, CartData state) {
    prime(ctx, target, std::get<contracts::ExplosiveCart>(state.device), true);
    target.minecart().load = CartRecord(std::move(state));
}

void turn_explosive(RuleContext& ctx, EntityId id, bool activated, bool collided, double fall) {
    auto* cart = ctx.entity(id);
    if (!cart || cart->kind != EntityKind::minecart || cart->minecart().load.type() != CartType::tnt) return;
    auto data = *cart->minecart().load;
    auto& bomb = std::get<contracts::ExplosiveCart>(data.device);
    if (activated) prime(ctx, *cart, bomb, false);
    const auto moving = horizontal_squared(cart->velocity);
    const bool timed = !bomb.fuse;
    if (bomb.fuse > 0) --bomb.fuse;
    if (bomb != std::get<contracts::ExplosiveCart>(cart->minecart().load->device))
        cart->minecart().load = CartRecord(std::move(data));
    if (fall >= 3.) explode_cart(ctx, *cart, fall / 10.);
    else if (timed || (collided && moving >= .01)) explode_cart(ctx, *cart, std::sqrt(moving));
}

bool damage(RuleContext& ctx, EntityId id, float amount, Impact cause, const Entity* projectile) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return false;
    const auto* target = ctx.peek_entity(id);
    if (!target || !(amount >= 0.f) || !std::isfinite(amount)) return false;
    const bool boat = target->kind == EntityKind::boat;
    if (boat ? target->boat().fittings.invulnerable : target->kind != EntityKind::minecart) return false;
    const auto& load = target->vehicle_load();
    auto data = load ? *load : CartData{};
    const bool bomb = data.type == CartType::tnt;
    if (bomb && cause == Impact::fire && projectile && tnt_explodes(ctx)) {
        contracts::PlayerKey owner{};
        EntityId initiator{};
        if (projectile->kind == EntityKind::arrow && projectile->arrow().shot) {
            const auto& shot = *projectile->arrow().shot;
            if (shot.mob) {
                if (const auto* shooter = ctx.find_archer(shot.mob_owner())) initiator = shooter->id;
            } else owner = shot.player_owner();
        } else if (projectile->kind == EntityKind::trident) {
            owner = projectile->trident().owner;
            if (projectile->trident().mob_owner != entity::Uuid{})
                if (const auto* source = ctx.find_drowned(projectile->trident().mob_owner)) initiator = source->id;
        } else if (projectile->fireball_family()) {
            const auto source = fireball_actor(ctx, projectile->fireball().owner, projectile->position);
            owner = source.player;
            initiator = source.mob;
        }
        if (owner != contracts::PlayerKey{} && !ctx.presence_of(owner)) owner = {};
        if (!initiator.value && owner == contracts::PlayerKey{}) initiator = projectile->id;
        const auto v = projectile->velocity;
        explode_cart(ctx, *target, std::sqrt(horizontal_squared(v) + v.y * v.y), owner, initiator);
        return true;
    }
    data.damage += amount * 10.f;
    if (!std::isfinite(data.damage)) return false;
    data.hurt = 10;
    data.reversed = !data.reversed;
    const bool ignite = bomb && (cause != Impact::ordinary || (data.damage > 40.f && fast_explosive(*target)));
    if (!ignite && data.damage > 40.f) {
        if (!can_break(ctx, *target, true)) return false;
        destroy(ctx, *target, true, RemovalReason::hurt);
        return true;
    }
    const auto cell = contracts::block_of(target->position);
    const auto value = std::bit_cast<std::uint32_t>(data.damage);
    auto& entity = *ctx.entity(id);
    if (ignite) prime_after_hit(ctx, entity, std::move(data));
    else entity.vehicle_load() = CartRecord(std::move(data));
    ctx.record(boat ? TraceKind::boat_damaged : TraceKind::cart_damaged, cell, id.value, value);
    return true;
}
} // namespace circuit::gameplay::detail::cart
