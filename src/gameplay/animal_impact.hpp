// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "animal_resistance.hpp"
#include "creeper_hit.hpp"
#include "fireball_actor.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/context.hpp>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {
[[nodiscard]] constexpr bool undead_variant(EntityKind kind) noexcept {
    return kind == EntityKind::husk || kind == EntityKind::wither_skeleton;
}

inline bool magic_impact(const Entity& source) noexcept {
    return source.kind == EntityKind::splash || source.kind == EntityKind::area_effect_cloud ||
           source.kind == EntityKind::evoker_fangs;
}

// A skull whose shooter is gone hurts by magic: it neither pushes nor
// meets armor. The blast that follows is an ordinary explosion.
[[nodiscard]] inline bool stray_skull(RuleContext& ctx, const Entity& source, BlastImpact blast) {
    return source.kind == EntityKind::wither_skull && !blast.radial &&
           !fireball_actor(ctx, source.fireball().owner, source.position).living();
}

// Immunity checks the current player, independently of ammunition
// pickup rights or the player's mode at release.
[[nodiscard]] inline bool creative_arrow(RuleContext& ctx, const Entity* source,
                                         contracts::PlayerKey owner) {
    if (!source || source->kind != EntityKind::arrow || owner == contracts::PlayerKey{} ||
        !source->arrow().shot || source->arrow().shot->player_owner() != owner || !ctx.presence_of(owner))
        return false;
    const auto* player = ctx.peek_player(owner);
    return player && player->avatar && player->avatar->game_mode == 1 &&
           player->avatar->dimension == ctx.dimension();
}

// A body that strikes, bites or stings by itself. A creeper only explodes.
inline bool living_source(const Entity& e) noexcept {
    return e.uses_mob_payload() || e.undead_family() || e.spider_family() || e.kind == EntityKind::endermite;
}

// The blast pushes radially, even after a horizontally travelling
// rocket crosses the target and comes to rest on its far side.
inline contracts::Vec3 impact_direction(const Entity& projectile, Entity& target, bool fresh) noexcept {
    if (living_source(projectile))
        return {target.position.x - projectile.position.x, 0., target.position.z - projectile.position.z};
    if (projectile.kind == EntityKind::evoker_fangs && projectile.fangs().owner == entity::Uuid{}) return {};
    if (projectile.kind != EntityKind::firework_rocket && projectile.kind != EntityKind::evoker_fangs)
        return projectile.velocity;
    const auto dx = target.position.x - projectile.position.x, dz = target.position.z - projectile.position.z;
    if (!fresh || dx * dx + dz * dz >= 1.e-5) return {dx, 0., dz};
    // Nearly coincident centers still produce a full horizontal push.
    // Choose a bearing from the target's saved stream on the working copy.
    auto random = LevelRandom::from_state(target.own_random);
    const auto angle = random.next_double() * (2. * std::numbers::pi);
    target.own_random = random.state();
    return {std::cos(angle), 0., std::sin(angle)};
}

inline void record_indirect_source(RuleContext& ctx, const Entity& projectile, contracts::Vec3 impact,
                                   contracts::PlayerKey owner, bool piercing = false) {
    const auto cell = contracts::block_of(impact);
    if (projectile.kind == EntityKind::evoker_fangs) {
        if (owner != contracts::PlayerKey{})
            ctx.record(TraceKind::fang_hurt, cell, owner.hi, owner.lo, projectile.id.value);
        else {
            const auto uuid = projectile.fangs().owner;
            const auto* caster = uuid == entity::Uuid{} ? nullptr : ctx.find_leash_holder(uuid);
            ctx.record(TraceKind::fang_strike, cell, caster ? caster->id.value : 0, 0, projectile.id.value);
        }
        return;
    }
    if (projectile.kind == EntityKind::area_effect_cloud && projectile.area_cloud().dragon_breath()) {
        record_fireball_source(ctx, projectile, impact);
        return;
    }
    if (projectile.kind == EntityKind::creeper || projectile.kind == EntityKind::end_crystal) {
        record_blast_source(ctx, projectile, cell, owner);
        return;
    }
    if (projectile.kind == EntityKind::snowball && projectile.snowball().caster != entity::Uuid{}) {
        const auto* caster = ctx.find_leash_holder(projectile.snowball().caster);
        const bool known = caster && caster->kind == EntityKind::snow_golem;
        ctx.record(TraceKind::snowball_mob_source, cell, known ? caster->id.value : 0, 0, projectile.id.value);
        return;
    }
    if (projectile.kind == EntityKind::splash && projectile.splash().mob_owner() != entity::Uuid{}) {
        const auto* caster = ctx.find_witch(projectile.splash().mob_owner());
        ctx.record(TraceKind::witch_splash_source, cell, caster ? caster->id.value : 0, 0, projectile.id.value);
        return;
    }
    if (projectile.kind == EntityKind::pufferfish) {
        ctx.record(TraceKind::pufferfish_mob_source, cell, projectile.id.value, 0, 0);
        return;
    }
    if (projectile.kind == EntityKind::arrow && projectile.arrow().shot && projectile.arrow().shot->mob) {
        const auto* shooter = ctx.find_archer(projectile.arrow().shot->mob_owner());
        ctx.record(TraceKind::skeleton_arrow_source, cell, shooter ? shooter->id.value : 0, 0, projectile.id.value);
        return;
    }
    if (projectile.kind == EntityKind::trident && projectile.trident().mob_owner != entity::Uuid{}) {
        const auto* shooter = ctx.find_drowned(projectile.trident().mob_owner);
        ctx.record(TraceKind::drowned_trident_source, cell, shooter ? shooter->id.value : 0, 0, projectile.id.value);
        return;
    }
    auto kind = piercing ? TraceKind::piercing_arrow_source : TraceKind::player_arrow_source;
    if (projectile.kind == EntityKind::trident) kind = TraceKind::trident_damage_source;
    if (projectile.kind == EntityKind::firework_rocket) kind = TraceKind::firework_damage_source;
    if (magic_impact(projectile)) kind = TraceKind::player_splash_source;
    ctx.record(kind, cell, owner.hi, owner.lo, projectile.id.value);
}

inline bool sonic_impact(const Entity& source) {
    return source.kind == EntityKind::warden && source.mob().warden.read().action == WardenAction::sonic;
}

// The same damage resolver serves a living melee source or a projectile.
// Do not attribute the attacker's living id to a fabricated projectile.
inline void record_mob_or_projectile(RuleContext& ctx, const Entity& target, const Entity& source,
                                     contracts::Vec3 impact, contracts::PlayerKey owner, bool piercing,
                                     BlastImpact blast = {}) {
    if (source.kind == EntityKind::minecart || source.kind == EntityKind::primed_tnt ||
        (source.kind == EntityKind::wither && blast.radial)) {
        record_blast_source(ctx, source, contracts::block_of(impact), owner, blast.initiator);
        return;
    }
    if (source.directional_projectile()) {
        record_fireball_source(ctx, source, impact, blast.radial);
        return;
    }
    if (living_source(source)) {
        ctx.record(TraceKind::mob_melee_source, contracts::block_of(target.position), source.id.value,
                   target.id.value, sonic_impact(source));
        return;
    }
    record_indirect_source(ctx, source, impact, owner, piercing);
}

// The outcome of a contact that was accepted: the points asked for and the
// health on both sides of them.
struct Outcome {
    float points{}, before{}, after{};
    bool guarded{}; // it added to a hit of the same window
};

// A wet hurt sound uses the body in the water at this instant, not
// the eye or the final position reported at the end of the turn.
[[nodiscard]] bool submerged_drowned(RuleContext&, const Entity&);

// Capture the actual point of contact. A later turn may displace or
// remove the animal before the frame reaches an observer.
inline void arrow_sound_origin(RuleContext& ctx, const Entity& body, contracts::Vec3 at, Outcome wound,
                        std::uint32_t source = 0, const Entity* attacker = nullptr) {
    namespace cue = contracts::animal_arrow_event;
    // The damage command already recorded a type that has no flag here.
    if (cue::environment(source) == cue::Environment::named) source &= 0xffffffU;
    if (attacker && attacker->kind == EntityKind::warden) {
        ctx.record(sonic_impact(*attacker) ? TraceKind::warden_sonic : TraceKind::warden_attack,
                   contracts::block_of(attacker->position), attacker->id.value, body.id.value, 0);
    }
    const auto eighths = [](double v) { return static_cast<std::uint32_t>(static_cast<std::int32_t>(8 * v)); };
    const auto pair = [](std::uint32_t a, std::uint32_t b) { return (std::uint64_t{a} << 32) | b; };
    const auto species = animal_species(body.kind);
    const bool zombie = body.undead_family();
    const bool child = equipped_kind(body.kind) ? young_equipped(body) :
                       body.kind == EntityKind::villager && body.resident().age < 0;
    const bool young = body.zombie_family() ? body.zombie().baby : child || (species && body.animal().timers.age < 0);
    const auto flags = static_cast<std::uint32_t>(species.value_or(contracts::AnimalSpecies{})) |
                       (zombie ? contracts::animal_arrow_event::zombie : 0U) |
                       (zombie && body.undead().silent ? contracts::animal_arrow_event::undead_silent : 0U) |
                       (body.kind == EntityKind::zombie_villager ? contracts::animal_arrow_event::ground_flags(
                           contracts::GroundSpecies::zombie_villager, body.undead().silent) : 0U) |
                       (body.slime_family() ? contracts::animal_arrow_event::slime_flags(
                           body.kind == EntityKind::magma_cube, body.mob().slime.size == 1, body.mob().silent) :
                        body.uses_mob_payload() ? contracts::animal_arrow_event::ground_flags(
                           ground_species(body.kind), body.mob().silent) : 0U) |
                       (body.spider_family() ? contracts::animal_arrow_event::spider_flags(
                           body.kind == EntityKind::cave_spider, body.spider().silent) : 0U) |
                       (body.kind == EntityKind::creeper ? contracts::animal_arrow_event::zombie |
                           contracts::animal_arrow_event::creeper |
                           (body.creeper().silent ? contracts::animal_arrow_event::creeper_silent : 0U) : 0U) |
                       contracts::animal_arrow_event::fish_flags(fish_species(body.kind)) |
                       (body.fish_family() && body.fish().silent ? contracts::animal_arrow_event::fish_silent : 0U) |
                       (undead_variant(body.kind) ?
                            contracts::animal_arrow_event::variant_flags(body.kind == EntityKind::wither_skeleton) :
                            contracts::animal_arrow_event::skeleton_flags(skeleton_species(body.kind))) |
                       (wound.points > 0.f ? resistance_flag(body, wound.before, wound.after) : 0U) |
                       (body.kind == EntityKind::zombified_piglin ? contracts::animal_arrow_event::zombified_piglin : 0U) |
                       (body.kind == EntityKind::drowned ? contracts::animal_arrow_event::drowned : 0U) |
                       (submerged_drowned(ctx, body) ? contracts::animal_arrow_event::submerged : 0U) |
                       (!wound.after ? 256U : 0U) | (young ? 512U : 0U) |
                       (wound.guarded ? 1024U : 0U) | source;
    ctx.record(TraceKind::animal_arrow_sound, contracts::block_of(at), body.id.value,
               pair(eighths(at.x), eighths(at.z)), pair(eighths(at.y), flags));
}
} // namespace circuit::gameplay::detail
