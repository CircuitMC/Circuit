// SPDX-License-Identifier: AGPL-3.0-only
#include "splash.hpp"
#include "ominous_item.hpp"
#include "entity_bearing.hpp"
#include "firework.hpp"
#include "ownerless_projectile.hpp"
#include "wind_charge.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail {
namespace {

std::optional<EntityKind> projectile(const ItemStack& item, int protocol) {
    switch (item.item) {
    case items::fire_charge: return EntityKind::small_fireball;
    case items::firework_rocket: return EntityKind::firework_rocket;
    case items::arrow: case items::spectral_arrow: case items::tipped_arrow: return EntityKind::arrow;
    case items::snowball: return EntityKind::snowball;
    case items::experience_bottle: return EntityKind::experience_bottle;
    case items::lingering_potion: case items::splash_potion: return EntityKind::splash;
    case items::trident: return EntityKind::trident;
    default: break;
    }
    if (throwable_egg(item.item, protocol)) return EntityKind::egg;
    if (items::info(item.item)->name == "minecraft:wind_charge") return EntityKind::wind_charge;
    return {};
}

std::optional<Entity> release(RuleContext& ctx, Vec3 origin, ItemStack item, LevelRandom& random, int& sound) {
    if (!items::valid(item.item)) return {};
    const auto kind = projectile(item, ctx.bundle().protocol);
    if (!kind) {
        Entity drop;
        drop.position = origin;
        drop.velocity = {(random.next_double() - .5) * .2, .2, (random.next_double() - .5) * .2};
        drop.item().stack = std::move(item);
        drop.item().pickup_delay = 0;
        return drop;
    }

    item.count = 1;
    const auto shot = *kind;
    if (item.item == items::lingering_potion && !potion_dose(ctx.data(), item, true)) return {};
    const bool bottle = shot == EntityKind::splash || shot == EntityKind::experience_bottle;
    const bool rocket = shot == EntityKind::firework_rocket;
    const bool fire = shot == EntityKind::small_fireball;
    // Fit the downward launch to the observed dispenser velocity envelopes.
    const float speed = fire ? 1.f : rocket ? .5f : bottle ? 1.375f : 1.1f;
    const double spread = fire ? .11485 : .0172275 * (rocket ? 1 : bottle ? 3 : 6);
    const auto component = [&](int sign) {
        const auto first = random.next_double();
        return speed * (sign + spread * (first - random.next_double()));
    };
    const Vec3 motion{component(0), component(-1), component(0)};
    const auto yaw = arrow_angle(motion.z, motion.x);
    const auto pitch = arrow_angle(std::hypot(motion.x, motion.z), motion.y);
    Entity e(shot);
    e.position = origin;
    e.velocity = motion;
    if (rocket) {
        const auto stars = rocket_payload(ctx, item);
        if (!stars) return {};
        e = make_rocket({}, origin, motion, true, item, *stars, random);
        sound = 1004;
    } else if (shot == EntityKind::wind_charge) {
        e = create_wind_charge(shot, origin, motion, {}, ctx.bundle());
        sound = 1051;
    } else if (fire) {
        auto& ball = e.fireball();
        ball.yaw = yaw;
        ball.pitch = pitch;
        ball.item = item;
        ball.fire = ctx.bundle().protocol == 769 ? -1 : 0;
        if (!e.supports_fireball(ctx.bundle())) return {};
        sound = 1018;
    } else if (shot == EntityKind::trident) {
        auto& spear = e.trident();
        spear.ownerless = true;
        spear.projectile = item;
        spear.yaw = yaw;
        spear.pitch = pitch;
        spear.fire = ctx.bundle().protocol == 769 ? -1 : 0;
        spear.pickup = 0;
        if (!e.supports_trident(ctx.bundle())) return {};
    } else {
        if (!ownerless_projectile(e, item, yaw, pitch)) return {};
        if (shot == EntityKind::arrow) e.arrow().shot->pickup_disabled = true;
    }
    keep_random(e, random);
    if (!e.has_active_kind(ctx.bundle().rules->id) || entity_payload_fault(e)) return {};
    return e;
}
} // namespace

void run_ominous_item(RuleContext& ctx, EntityId id, Entity& actor) {
    const auto origin = actor.position;
    const auto cell = contracts::block_of(origin);
    auto& o = actor.ominous_item();
    if (actor.tick_count != UINT32_MAX) ++actor.tick_count;
    if (o.fire > 0) --o.fire;
    const auto elapsed = static_cast<std::int64_t>(actor.tick_count);
    if (o.after == elapsed + 36 && !o.silent)
        ctx.record(TraceKind::ominous_item_ready, cell, id.value);
    if (o.after > elapsed) return;
    if (!o.item.empty()) {
        if (!ctx.can_spawn_linked(1)) return;
        auto random = own_random(actor);
        int sound{};
        auto result = release(ctx, origin, o.item, random, sound);
        if (!result) return;
        result->last_tick = ctx.now();
        if (sound) ctx.record(TraceKind::ominous_item_launch, cell, id.value, static_cast<unsigned>(sound));
        record_spawn(ctx, ctx.spawn_entity(*result), *result);
        ctx.record(TraceKind::ominous_item_launch, cell, id.value, 3021, 1);
    }
    ctx.record(TraceKind::entity_removed, cell, id.value, static_cast<std::uint64_t>(RemovalReason::despawned));
    ctx.remove_entity(id);
}
} // namespace circuit::gameplay::detail
