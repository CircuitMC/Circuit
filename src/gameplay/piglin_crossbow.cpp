// SPDX-License-Identifier: AGPL-3.0-only
#include "nether_mobs.hpp"
#include "bow_effects.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "item_wear.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::nether {
using namespace contracts;
namespace {
struct Enchantments {
    std::uint8_t quick{}, piercing{}, extra{};
};

Enchantments enchantments_on(const GameData& data, const ItemStack& weapon) {
    Enchantments result;
    if (!data.enchantments_of || weapon.components.empty()) return result;
    for (const auto& [id, level] : data.enchantments_of(weapon.components, false)) {
        if (level <= 0) continue;
        if (id == data.crossbow.quick_charge) result.quick = static_cast<std::uint8_t>(std::min(5, level));
        if (id == data.crossbow.piercing) result.piercing = static_cast<std::uint8_t>(std::min(255, level));
        if (id == data.crossbow.multishot) result.extra = static_cast<std::uint8_t>(std::min(2, level));
    }
    return result;
}

void cue(RuleContext& ctx, const Entity& e, TraceKind sound, float pitch = 1.f) {
    if (e.kind == EntityKind::pillager) {
        switch (sound) {
        case TraceKind::piglin_draw: sound = TraceKind::pillager_draw; break;
        case TraceKind::piglin_draw_middle: sound = TraceKind::pillager_draw_middle; break;
        case TraceKind::piglin_loaded: sound = TraceKind::pillager_loaded; break;
        case TraceKind::piglin_shot: sound = TraceKind::pillager_shot; break;
        default: break;
        }
    }
    if (!e.mob().silent) projectile_sound(ctx, sound, e.id, e.position, pitch);
}

void load(RuleContext& ctx, Entity& e, ItemStack& weapon, const Enchantments& ench) {
    auto& a = e.mob().edit_equipped();
    const auto duration = std::max(1, 25 - 5 * ench.quick);
    a.charging = true;
    if (a.charge < duration) ++a.charge;
    if (a.charge == 5) cue(ctx, e, TraceKind::piglin_draw);
    if (a.charge == 13 && !ench.quick) cue(ctx, e, TraceKind::piglin_draw_middle);
    if (a.charge < duration) return;
    const auto count = static_cast<unsigned>(1 + ench.extra * 2);
    const std::vector<ItemStack> ammo(count, {items::arrow, 1});
    const auto patch = ctx.data()->with_charged_projectiles(weapon.components, ammo);
    if (!patch) return;
    weapon.components = *patch;
    a.charge = 0;
    a.charging = false;
    auto rng = own_random(e);
    const auto pitch = 1.f / (.5f * rng.next_float() + 1.f) + .2f;
    a.shot_delay = static_cast<std::uint8_t>(20 + rng.next_int(20));
    keep_random(e, rng);
    cue(ctx, e, TraceKind::piglin_loaded, pitch);
}

void release(RuleContext& ctx, Entity& e, ItemStack& weapon, const std::vector<ItemStack>& loaded,
             Vec3 target, const Enchantments& ench) {
    auto origin = e.position;
    origin.y += *entity_eye_height(e);
    origin.y -= .1f;
    if (!ctx.world().contains_position_y(origin.y) || !ctx.chunk_generation(chunk_of(block_of(origin))) ||
        !ctx.final_ids() || !ctx.can_spawn_linked(loaded.size()) || e.uuid == entity::Uuid{}) return;
    for (auto& ammo : loaded) {
        if (ammo.count != 1 || (ammo.item != items::arrow && ammo.item != items::tipped_arrow &&
            ammo.item != items::spectral_arrow)) return;
    }
    const auto patch = ctx.data()->with_charged_projectiles(weapon.components, {});
    if (!patch) return;
    const auto x = target.x - origin.x, z = target.z - origin.z;
    const auto y = target.y - origin.y + .2 * std::hypot(x, z);
    const auto distance = std::hypot(x, y, z);
    if (distance < 1.e-4) return;
    auto rng = own_random(e);
    const auto effects = bow_effects(ctx.data(), weapon);
    const auto spread = .0172275 * (14 - 4 * static_cast<int>(ctx.difficulty()));
    std::vector<Entity> salvo;
    weapon.components = *patch;
    const auto launcher = weapon;
    for (const auto& ammo : loaded) {
        const auto index = salvo.size();
        const auto angle = ((index + 1) / 2) * (index % 2 ? -10. : 10.) * std::numbers::pi / 180.;
        LevelRandom flight(rng.next_long());
        const auto axis = [&](double direction) {
            const auto first = flight.next_double();
            return (direction / distance + (first - flight.next_double()) * spread) * 1.6f;
        };
        auto& arrow = salvo.emplace_back(EntityKind::arrow);
        arrow.position = origin;
        arrow.velocity = {axis(x * std::cos(angle) - z * std::sin(angle)), axis(y),
                          axis(z * std::cos(angle) + x * std::sin(angle))};
        auto& shot = arrow.arrow().shot.emplace();
        shot.set_mob_owner(e.uuid);
        shot.has_origin = shot.pickup_disabled = true;
        shot.weapon = launcher;
        if (ammo.item != items::arrow || !ammo.components.empty()) shot.projectile = ammo;
        const auto v = arrow.velocity;
        shot.yaw = arrow_angle(v.z, v.x);
        shot.pitch = arrow_angle(std::hypot(v.x, v.z), v.y);
        shot.pierce = ench.piercing;
        shot.power = effects.power;
        shot.punch = effects.punch;
        arrow.arrow().fire = effects.flame ? 2000 : ctx.bundle().protocol == 769 ? -1 : 0;
        keep_random(arrow, flight);
        if (!weapon.empty() && item_wear::limit(weapon) &&
            !spares_durability(weapon, ctx.data(), std::bit_cast<std::uint64_t>(rng.next_long())))
            item_wear::one(weapon);
    }
    keep_random(e, rng);
    cue(ctx, e, TraceKind::piglin_shot);
    for (const auto& arrow : salvo) record_spawn(ctx, ctx.spawn_entity(arrow), arrow);
}
} // namespace

bool crossbow(RuleContext& ctx, Entity& e, Vec3 target, double height) {
    const bool pillager = e.kind == EntityKind::pillager;
    if (e.kind != EntityKind::piglin && !pillager) return false;
    auto& state = e.mob().edit_equipped();
    auto& hands = state.profile.gear;
    auto& bow = hands[pillager && hands[0].item != items::crossbow ? 1 : 0];
    if (bow.item != items::crossbow) return false;
    const auto* data = ctx.data();
    if (!data || !data->charged_projectiles_of || !data->with_charged_projectiles) return true;
    const auto p = e.position;
    if (pillager && state.sight < 5) ++state.sight;
    if (std::hypot(target.x - p.x, target.y - p.y, target.z - p.z) > 8. ||
        (pillager && state.sight < 5)) return true;
    const auto ammo = data->charged_projectiles_of(bow.components);
    if (!ammo) return true;
    const auto ench = enchantments_on(*data, bow);
    if (ammo->empty()) load(ctx, e, bow, ench);
    else if (!state.shot_delay || !--state.shot_delay) {
        target.y += height / 3.;
        release(ctx, e, bow, *ammo, target, ench);
    }
    return true;
}
} // namespace circuit::gameplay::detail::nether
