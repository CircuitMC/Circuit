// SPDX-License-Identifier: AGPL-3.0-only
#include "warden.hpp"
#include "warden_brain.hpp"
#include "sensor.hpp"
#include <algorithm>
#include <cmath>
#include "creeper.hpp"
#include "internal.hpp"
#include "monster_habitat.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/ground_mob.hpp>

namespace circuit::gameplay::detail {
namespace {
using namespace contracts;

bool emerge_at(RuleContext& ctx, Entity& actor, BlockPos column) {
    if (!within_border(column) || !ctx.chunk_generation(chunk_of(column))) return false;
    const auto shape = ctx.world();
    const auto release = ctx.bundle().schema.content_release;
    // Emergency summons do not use natural monster floor or light
    // filters. Upper slabs, leaves, glass and bedrock can all support one.
    for (int y = column.y + 6; y >= column.y - 6; --y) {
        if (y <= shape.min_y || !shape.contains_y(y + 2)) continue;
        const auto floor = ctx.block({column.x, y - 1, column.z});
        const auto raw = physics::registry_state_of(floor);
        if (!raw || !registry::sturdy_face(*raw, Direction::up, release)) continue;
        actor.position = {column.x + .5, static_cast<double>(y), column.z + .5};
        // Check standing clearance before starting the emergence animation.
        if (spawning::spawn_space(ctx, entity_box(actor), false)) return true;
    }
    return false;
}
} // namespace

bool warden_nearby(RuleContext& ctx, BlockPos origin) {
    const auto x = origin.x + .5, y = origin.y + .5, z = origin.z + .5;
    const physics::Aabb region{x - 24, y - 24, z - 24, x + 24, y + 24, z + 24};
    // The index uses feet. A tall entity's head can overlap from below.
    for (const auto id : ctx.warden_listeners({origin.x - 24, origin.y - 27, origin.z - 24},
                                               {origin.x + 24, origin.y + 24, origin.z + 24})) {
        const auto* actor = ctx.peek_entity(id);
        if (actor && actor->mob().health && region.intersects(entity_box(*actor))) return true;
    }
    return false;
}

bool try_summon_warden(RuleContext& ctx, BlockPos origin) {
    Entity actor{EntityKind::warden};
    // Preparation assigns the private random stream only after a
    // successful position search. Before then this is a prototype.
    if (ctx.bundle().rules->id != contracts::portal_rules || !ctx.difficulty() ||
        !ctx.game_rule("doWardenSpawning") || !ctx.final_ids() || !ctx.can_spawn_linked(1)) return false;
    for (unsigned attempt = 0; attempt < 20; ++attempt) {
        const BlockPos column{origin.x + ctx.random_int(11) - 5, origin.y, origin.z + ctx.random_int(11) - 5};
        if (!emerge_at(ctx, actor, column)) continue;
        prepare_hostile_mob(ctx, actor);
        auto& m = actor.mob();
        m.yaw = m.head_yaw = 360.f * ctx.random_float();
        auto& state = m.warden.edit();
        state.action = WardenAction::emerge;
        state.action_ticks = WardenState::duration(state.action);
        const auto id = ctx.spawn_entity(actor);
        projectile_sound(ctx, TraceKind::warden_sound, EntityId{std::to_underlying(WardenSound::agitated)},
                         actor.position, 1.f);
        record_spawn(ctx, id, actor);
        return true;
    }
    return false;
}

namespace wardens {

void sound(RuleContext& ctx, const Entity& actor, WardenSound effect, float pitch) {
    if (!actor.mob().silent)
        projectile_sound(ctx, TraceKind::warden_sound, EntityId{std::to_underlying(effect)}, actor.position, pitch);
}

std::uint8_t anger(const WardenState& state, entity::Uuid who) {
    const auto it = std::ranges::lower_bound(state.suspects, who, {}, &WardenSuspect::uuid);
    return it != state.suspects.end() && it->uuid == who ? it->anger : 0;
}

void provoke(Entity& actor, entity::Uuid who, unsigned points) {
    if (who == entity::Uuid{} || who == actor.uuid || actor.kind != EntityKind::warden ||
        actor.mob().no_ai || !actor.mob().health) return;
    auto& state = actor.mob().warden.edit();
    if (state.buried()) return;
    auto& list = state.suspects;
    auto it = std::ranges::lower_bound(list, who, {}, &WardenSuspect::uuid);
    if (it == list.end() || it->uuid != who) {
        if (list.size() == 65535) return;
        it = list.insert(it, WardenSuspect{who});
    }
    it->anger = static_cast<std::uint8_t>(std::min(150U, it->anger + points));
    state.dig_cooldown = 1200;
}

bool player_target(RuleContext& ctx, PlayerKey key) {
    const auto* p = ctx.peek_player(key);
    if (!p || !p->avatar || p->avatar->dimension != ctx.dimension()) return false;
    const auto& a = *p->avatar;
    return !a.living.dead && !a.awaiting_credits && (a.game_mode == 0 || a.game_mode == 2);
}

bool creature_target(const Entity& e) {
    if (e.kind == EntityKind::warden || e.returns) return false;
    if (e.has_ground_body()) return e.hostile_mob().health && !e.hostile_mob().invulnerable;
    if (e.undead_family()) return e.undead().health && !e.undead().invulnerable;
    if (e.kind == EntityKind::endermite) return e.endermite().health != 0;
    if (e.fish_family()) return e.fish().health && !e.fish().invulnerable;
    return animal_species(e.kind) && !e.animal().injury.dead(e.kind);
}

std::optional<EntityId> nearby_creature(RuleContext& ctx, const Entity& actor, entity::Uuid who) {
    const auto p = block_of(actor.position);
    for (const auto id : ctx.entities_in_cells({p.x - 24, p.y - 24, p.z - 24}, {p.x + 24, p.y + 24, p.z + 24})) {
        const auto* e = ctx.peek_entity(id);
        if (e && e->uuid == who && creature_target(*e)) return id;
    }
    return {};
}

void listen(RuleContext& ctx, Entity& actor) {
    auto& m = actor.mob();
    auto& state = m.warden.edit();
    if (!state.pending) return;
    auto& motion = *state.pending;
    if (!motion.delay) {
        if (motion.tick >= ctx.now()) return;
        motion.tick = 0;
        motion.delay = static_cast<std::uint8_t>(motion.distance);
    }
    if (motion.delay > 1) {
        --motion.delay;
        return;
    }
    const auto signal = motion.signal;
    state.pending.reset();
    if (state.buried() || state.vibration_cooldown) return;
    state.vibration_cooldown = 40;
    state.dig_cooldown = 1200;
    ctx.record(TraceKind::warden_status, block_of(actor.position), actor.id.value, 61);
    auto random = own_random(actor);
    const float first = random.next_float();
    sound(ctx, actor, WardenSound::notice, 1.f + (first - random.next_float()) * .2f);
    keep_random(actor, random);

    const bool projectile = signal.projectile_owner != entity::Uuid{};
    const auto who = projectile ? signal.projectile_owner : signal.source;
    if (who != entity::Uuid{}) {
        const PlayerKey key{who.high, who.low};
        const auto player = ctx.presence_of(key);
        if (player ? (!player->spectator && player_target(ctx, key)) : nearby_creature(ctx, actor, who).has_value()) {
            const bool warned = projectile && !state.projectile_cooldown;
            provoke(actor, who, warned ? 10 : 35);
            if (projectile) state.projectile_cooldown = 100;
            if (state.action != WardenAction::roar)
                sound(ctx, actor, anger(state, who) >= 40 ? WardenSound::listen_angry : WardenSound::listen);
        }
    }
    if (m.activity.target == PlayerKey{} && m.victim == entity::Uuid{}) {
        state.sniff_cooldown = 100;
        state.disturbance_ticks = 100;
        state.disturbance = block_of(signal.origin);
    }
}
} // namespace wardens

void warden_vibration(RuleContext& ctx, const vibration::Signal& signal) {
    const auto origin = block_of(signal.origin);
    const auto now = ctx.now();
    for (const auto id : ctx.warden_listeners({origin.x - 16, origin.y - 19, origin.z - 16},
                                               {origin.x + 16, origin.y + 16, origin.z + 16})) {
        const auto* actor = ctx.peek_entity(id);
        if (!actor || (signal.source != entity::Uuid{} && actor->uuid == signal.source)) continue;
        const auto& m = actor->mob();
        const auto& state = m.warden.read();
        const auto& current = state.pending;
        if (!m.health || m.no_ai || state.buried() || state.vibration_cooldown ||
            (current && (current->delay || current->tick != now))) continue;
        const Vec3 ear{actor->position.x, actor->position.y + ground_body(*actor).eyes, actor->position.z};
        const auto dx = ear.x - signal.origin.x, dy = ear.y - signal.origin.y, dz = ear.z - signal.origin.z;
        const auto squared = dx * dx + dy * dy + dz * dz;
        if (squared > 16. * 16.) continue;
        const auto distance = static_cast<float>(std::sqrt(squared));
        if (current && (distance > current->distance ||
            (distance == current->distance && frequency(signal.event) <= frequency(current->signal.event)))) continue;
        if (signal.source != entity::Uuid{}) {
            const auto player = ctx.presence_of({signal.source.high, signal.source.low});
            if (player && (player->spectator || !wardens::player_target(ctx, player->player))) continue;
        }
        if (vibration::occluded(ctx, origin, block_of(ear))) continue;
        ctx.entity(id)->mob().warden.edit().pending = vibration::Pending{signal, distance, now};
    }
}

} // namespace circuit::gameplay::detail
