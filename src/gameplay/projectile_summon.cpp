// SPDX-License-Identifier: AGPL-3.0-only
#include "splash.hpp"
#include "projectile_summon.hpp"
#include "bow_effects.hpp"
#include "firework.hpp"
#include "item_wear.hpp"
#include "ownerless_projectile.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/level_random.hpp>

namespace circuit::gameplay::detail {
namespace {
bool arm(RuleContext& ctx, Entity& e, const contracts::ProjectileSummon& state) {
    const auto protocol = ctx.bundle().protocol;
    const auto& f = *state.flight;
    const auto& item = state.item;
    if (e.kind == EntityKind::firework_rocket) {
        // The command supplies the fuse. No random fuse is rolled.
        const auto stars = rocket_payload(ctx, item);
        if (!stars) return false;
        auto& r = e.rocket();
        r.projectile = item;
        r.angled = f.angled;
        r.left_owner = state.left_owner;
        r.yaw = state.yaw;
        r.pitch = state.pitch;
        r.life = f.life;
        r.lifetime = f.lifetime;
        r.explosions = stars->explosions;
        r.set_flight(protocol, {f.fire, state.launched});
        return e.supports_rocket(ctx.bundle());
    }
    if (e.kind == EntityKind::trident) {
        auto& t = e.trident();
        t.ownerless = true;
        t.projectile = item;
        t.left_owner = state.left_owner;
        t.launched = state.launched;
        t.yaw = state.yaw;
        t.pitch = state.pitch;
        t.in_ground = f.in_ground;
        t.life = f.life;
        t.shake = f.shake;
        t.fire = f.fire;
        t.pickup = f.pickup;
        t.dealt_damage = f.dealt_damage;
        return e.supports_trident(ctx.bundle());
    }
    const auto* data = ctx.data();
    auto single = item;
    single.count = 1;
    if (!ownerless_projectile(e, single, state.yaw, state.pitch, false)) return false;
    auto& arrow = e.arrow();
    auto& shot = *arrow.shot;
    if (item.count > 1) shot.projectile = item;
    if (f.weapon != ItemStack{}) {
        if (f.weapon.item != items::bow || !item_wear::fits(f.weapon, protocol) ||
            (!f.weapon.components.empty() && (!data || !data->enchantments_of))) return false;
        const auto stats = bow_effects(data, f.weapon);
        shot.weapon = f.weapon;
        shot.power = stats.power;
        shot.punch = stats.punch;
    }
    arrow.in_ground = f.in_ground;
    arrow.life = f.life;
    arrow.fire = f.fire < 0 ? 0 : f.fire;
    arrow.spectral_duration = f.duration;
    shot.extinguished = protocol == 769 && f.fire == 0;
    shot.pickup_disabled = f.pickup == 0;
    shot.creative_only = f.pickup == 2;
    if (item.item == items::tipped_arrow || !item.components.empty()) {
        if (!data || !data->arrow_effects_of || !data->arrow_effects_of(shot.effect_item())) return false;
    }
    shot.critical = f.critical;
    shot.shake = f.shake;
    shot.left_owner = state.left_owner;
    shot.launched = state.launched;
    return e.set_arrow_damage(f.damage) && e.supports_crossbow(ctx.bundle(), 0);
}
} // namespace

contracts::Result<std::function<void()>> plan_projectile_summon(RuleContext& ctx, const contracts::SummonEntity& c) {
    using contracts::ErrorCode;
    // apply_command has checked the record and the common summon path
    // has checked the destination. Validate item semantics before a draw.
    const auto protocol = ctx.bundle().protocol;
    const auto type = summoned_throw(c.type, protocol);
    if (!type || !c.projectile) return std::unexpected(ErrorCode::invalid_argument);
    const auto& state = *c.projectile;
    const auto& stack = state.item;
    if (type->directional() != state.directional.has_value()) return std::unexpected(ErrorCode::invalid_argument);
    if (state.directional) {
        if (!state.valid(c.type)) return std::unexpected(ErrorCode::invalid_argument);
        const auto kind = c.type == "minecraft:wither_skull" ? EntityKind::wither_skull :
                          c.type == "minecraft:shulker_bullet" ? EntityKind::shulker_bullet :
                          c.type == "minecraft:llama_spit" ? EntityKind::llama_spit :
                          c.type == "minecraft:wind_charge" ? EntityKind::wind_charge :
                          c.type == "minecraft:breeze_wind_charge" ? EntityKind::breeze_wind_charge :
                          c.type == "minecraft:dragon_fireball" ? EntityKind::dragon_fireball :
                          c.type == "minecraft:small_fireball" ? EntityKind::small_fireball : EntityKind::fireball;
        Entity ball(kind);
        ball.position = c.position;
        ball.velocity = c.velocity;
        ball.on_ground = state.on_ground;
        ball.seeded = true;
        const auto& d = *state.directional;
        auto& f = ball.fireball();
        f.owner = {d.owner_high, d.owner_low};
        f.item = stack;
        f.acceleration = d.acceleration;
        if (kind == EntityKind::shulker_bullet) f.guidance.edit() = d.guidance;
        f.yaw = state.yaw;
        f.pitch = state.pitch;
        f.fire = d.fire;
        f.power = d.power;
        f.launched = state.launched;
        f.left_owner = state.left_owner;
        f.silent = d.silent;
        f.invulnerable = d.invulnerable;
        f.no_gravity = d.no_gravity;
        f.glowing = d.glowing;
        auto tags = EntityTags::make(state.tags);
        if (!tags || !ball.set_projectile_tags(std::move(*tags)) || !ball.supports_fireball(ctx.bundle()) ||
            entity_payload_fault(ball)) return std::unexpected(ErrorCode::invalid_argument);
        if (!ball.has_active_kind(ctx.bundle().rules->id) || !ctx.final_ids() || !ctx.can_spawn_linked(1))
            return std::unexpected(ErrorCode::not_usable);
        return [&ctx, ball = std::move(ball)]() mutable {
            LevelRandom random(ctx.random_draws([](LevelRandom& stream) { return stream.next_long(); }));
            keep_random(ball, random);
            record_spawn(ctx, ctx.spawn_entity(ball), ball);
        };
    }
    if (!type->accepts(stack.item, protocol) || type->flight() != state.flight.has_value() ||
        !items::valid_damage(stack) || ((!state.flight || state.flight->pickup == 1) && stack.count > items::max_stack(stack)))
        return std::unexpected(ErrorCode::invalid_argument);

    const auto kind = type->item == items::trident ? EntityKind::trident :
                      type->item == items::firework_rocket ? EntityKind::firework_rocket :
                      type->flight() ? EntityKind::arrow :
                      type->item == items::snowball ? EntityKind::snowball :
                      type->item == items::egg ? EntityKind::egg :
                      type->item == items::ender_pearl ? EntityKind::ender_pearl :
                      type->item == items::experience_bottle ? EntityKind::experience_bottle : EntityKind::splash;
    const bool flask = stack.item == items::lingering_potion;
    const bool lingering = protocol == 769 ? flask : type->item == items::lingering_potion;
    if (kind == EntityKind::splash) {
        if (state.lingering != (flask || lingering)) return std::unexpected(ErrorCode::invalid_argument);
        if (!potion_dose(ctx.data(), stack, lingering))
            return std::unexpected(ErrorCode::not_usable);
    }
    if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
    Entity e(kind);
    e.position = c.position;
    e.velocity = c.velocity;
    e.on_ground = state.on_ground;
    if (state.flight) {
        if (!arm(ctx, e, state)) return std::unexpected(ErrorCode::invalid_argument);
    } else {
        if (!ownerless_projectile(e, stack, state.yaw, state.pitch, false))
            return std::unexpected(ErrorCode::invalid_argument);
        if (kind == EntityKind::splash) e.splash().lingering = lingering;
        auto& flight = *(kind == EntityKind::snowball ? e.snowball().thrown :
                         kind == EntityKind::egg ? e.egg().thrown :
                         kind == EntityKind::ender_pearl ? e.ender_pearl().thrown :
                         kind == EntityKind::experience_bottle ? e.experience_bottle().thrown : e.splash().thrown);
        flight.left_owner = state.left_owner;
        flight.launched = state.launched;
        flight.extinguished = protocol == 769 && state.launched;
    }
    auto tags = EntityTags::make(state.tags);
    if (!tags || !e.set_projectile_tags(std::move(*tags)) || entity_payload_fault(e))
        return std::unexpected(ErrorCode::invalid_argument);
    return [&ctx, e = std::move(e)]() mutable {
        LevelRandom random(ctx.random_draws([](LevelRandom& stream) { return stream.next_long(); }));
        keep_random(e, random);
        record_spawn(ctx, ctx.spawn_entity(e), e);
    };
}

} // namespace circuit::gameplay::detail
