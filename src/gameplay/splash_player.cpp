// SPDX-License-Identifier: AGPL-3.0-only
#include "splash.hpp"
#include "fangs.hpp"
#include "fireball_actor.hpp"
#include <circuit/contracts/splash_extinguish.hpp>
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "player_internal.hpp"
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {
namespace {
using contracts::PlayerKey;

void harm_player(RuleContext& ctx, PlayerInventory& inv, const Entity& potion, float amount,
                 EntityId fang_caster = {}, PlayerKey fang_owner = {}) {
    auto& avatar = *inv.avatar;
    const bool fang = potion.kind == EntityKind::evoker_fangs;
    const auto owner = fang ? fang_owner : potion_owner(potion);
    const bool breath = potion.kind == EntityKind::area_effect_cloud && potion.area_cloud().dragon_breath();
    auto cause = player::LivingSource::shooter(ctx, owner);
    const auto witch = potion.kind == EntityKind::splash ? potion.splash().mob_owner() : entity::Uuid{};
    EntityId caster_id{};
    if (const auto* caster = ctx.find_witch(witch)) {
        caster_id = caster->id;
        cause = player::LivingSource::mob(witch, entity_kind_name(caster->kind));
    }
    if (breath) {
        const auto caster = fireball_actor(ctx, potion.area_cloud().dragon_owner, potion.position);
        if (caster.player != PlayerKey{}) cause = player::LivingSource::player(caster.player);
        else if (caster.mob.value) {
            const auto* e = ctx.peek_entity(caster.mob);
            if (e) cause = player::LivingSource::mob(e->uuid, entity_kind_name(e->kind));
        }
    }
    if (fang_caster.value) {
        const auto* caster = ctx.peek_entity(fang_caster);
        if (caster) cause = player::LivingSource::mob(caster->uuid, entity_kind_name(caster->kind));
        if (ctx.difficulty() == 0) return;
        if (ctx.difficulty() == 1) amount = 1.f + amount * .5f;
        if (ctx.difficulty() == 3) amount *= 1.5f;
    }
    const auto harm = breath ? Harm::dragon_breath : Harm::magic;
    const auto result = player::hit(ctx, inv, avatar, harm, amount, true, 0., {}, {}, cause);
    if (!result.applied) return;

    const auto cell = contracts::block_of(avatar.position);
    double dx = avatar.position.x - potion.position.x;
    double dz = avatar.position.z - potion.position.z;
    const bool centered = std::hypot(dx, dz) < 1e-4;
    const float angle = centered ? 0.0f : arrow_angle(-dx, -dz) - avatar.yaw;
    auto flags = static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(angle)) << 32;
    flags |= static_cast<std::uint64_t>(harm);
    if (result.fresh) flags |= contracts::hurt_event::fresh;
    if (result.lethal) flags |= contracts::hurt_event::killed;
    double scale = 0;
    if (result.fresh && (!fang || fang_caster.value || fang_owner != PlayerKey{})) {
        const auto values = player::attributes(inv, ctx.data());
        const auto& resistance = values[static_cast<unsigned>(attributes::Attribute::knockback_resistance)];
        scale = 1.0 - attributes::value(resistance);
        if (scale > 0) flags |= contracts::hurt_event::impulse;
    }
    if (breath) record_fireball_source(ctx, potion, potion.position);
    else if (fang && fang_owner != PlayerKey{})
        ctx.record(TraceKind::fang_hurt, contracts::block_of(potion.position), fang_owner.hi, fang_owner.lo, potion.id.value);
    else if (fang)
        ctx.record(TraceKind::fang_strike, contracts::block_of(potion.position), fang_caster.value, 0, potion.id.value);
    else if (witch != entity::Uuid{})
        ctx.record(TraceKind::witch_splash_source, contracts::block_of(potion.position), caster_id.value, 0, potion.id.value);
    else ctx.record(TraceKind::player_splash_source, contracts::block_of(potion.position), owner.hi, owner.lo, potion.id.value);
    ctx.record(TraceKind::player_hurt, cell, inv.player.hi, inv.player.lo, flags);
    if (scale <= 0) return;
    if (centered) {
        // Center hits have a zero hurt angle but a full horizontal push.
        // Keep that direction stable over replay, independent of bystanders.
        auto rng = own_random(potion);
        const auto seed = static_cast<std::uint64_t>(rng.next_int()) ^ inv.player.hi ^ std::rotl(inv.player.lo, 17);
        LevelRandom direction(std::bit_cast<std::int64_t>(seed));
        const double theta = direction.next_double() * (2 * std::numbers::pi);
        dx = std::cos(theta);
        dz = std::sin(theta);
    }
    const auto v = damage::knock({0, -0.0784, 0}, 0.4f * scale, dx, dz, avatar.on_ground);
    const double drag = avatar.on_ground ? 0.6f * 0.91f : 0.91f;
    ctx.record(TraceKind::player_impulse, cell, contracts::double_bits(v.x * drag),
               contracts::double_bits((v.y - 0.08) * 0.98f), contracts::double_bits(v.z * drag));
}
} // namespace

void fangs::hurt(RuleContext& ctx, PlayerKey target, const Entity& source, EntityId caster, PlayerKey owner) {
    const auto* current = ctx.peek_player(target);
    if (!current || !current->avatar || current->avatar->living.dead ||
        current->avatar->dimension != ctx.dimension() || current->avatar->awaiting_credits ||
        current->avatar->game_mode == 3 || current->avatar->game_mode == 1) return;
    auto& inv = ctx.player(target);
    harm_player(ctx, inv, source, 6.f, caster, owner);
    if (inv.avatar->living.dead) {
        player_death(ctx, target, *inv.avatar);
        ctx.remove_dead_player(target);
    }
}

void splash_player(RuleContext& ctx, PlayerKey target, const Entity& potion, double strength,
                   const GameData::SplashEffects& contents) {
    if (!(strength > 0 && strength <= 1) || (!contents.water && contents.effects.empty())) return;
    const auto* current = ctx.peek_player(target);
    if (!current || !current->avatar || current->avatar->living.dead ||
        current->avatar->game_mode == 3 || current->avatar->dimension != ctx.dimension() ||
        current->avatar->awaiting_credits) return;
    if (contents.water && current->avatar->living.fire_ticks <= 0) return;
    auto& inv = ctx.player(target);
    auto& a = *inv.avatar;
    if (contents.water) {
        using namespace contracts::splash_extinguish;
        a.living.fire_ticks = damage::not_burning;
        ctx.record(TraceKind::splash_extinguished, contracts::block_of(a.position), target.hi, target.lo,
                   payload(Subject::player, a.position));
        return;
    }
    const bool cloud = potion.kind == EntityKind::area_effect_cloud;
    for (auto [id, level] : contents.effects) {
        const auto announce = [&](const effects::Level& applied, bool added) {
            const auto bits = contracts::splash_effect::pack(id, applied.amplifier, applied.duration, applied.ambient,
                                                              applied.particles, applied.icon, added);
            ctx.record(cloud ? TraceKind::player_cloud_effect : TraceKind::player_splash_effect,
                       contracts::block_of(cloud ? potion.position : a.position), target.hi, target.lo, bits);
        };
        if (!effects::instant(id)) {
            if (!level.duration) continue;
            if (!cloud) {
                level.duration = splash_duration(level.duration, strength);
                if (level.duration != effects::infinite && level.duration <= 20) continue;
            }
            const bool added = !living::amplifier(a.living, id);
            if (living::give(a.living, id, level)) {
                const auto& active = a.living.effects;
                const auto visible = std::ranges::find(active, id, &effects::Effect::id);
                announce(visible->levels.front(), added);
            }
        } else if (id == 22) {
            const auto before = a.food;
            const auto saturation = a.saturation;
            const auto points = std::min(level.amplifier + 1, 20);
            a.food = std::min(20, a.food + points);
            a.saturation = std::min(static_cast<float>(a.food), a.saturation + 2.0f * points);
            if (before != a.food || saturation != a.saturation) announce(level, false);
        } else {
            const float amount = splash_amount(id, level.amplifier, strength);
            if (amount <= 0) continue;
            if (id == 5) {
                const auto before = a.living.health;
                living::heal(a.living, amount);
                if (before != a.living.health) announce(level, false);
            } else {
                harm_player(ctx, inv, potion, amount);
            }
            if (a.living.dead) {
                player_death(ctx, target, a);
                ctx.remove_dead_player(target);
                return;
            }
        }
    }
    living::finish_tick(a.living);
}
} // namespace circuit::gameplay::detail
