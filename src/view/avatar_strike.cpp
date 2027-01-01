// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::view {
using namespace contracts;

// The rules put an attack and all its sweeps and reflections under one
// admission. Their sounds and motion wrap each other in the protocol.
void Sessions::avatar_strike(std::span<const TraceRecord>& group, net::Outbox& out) {
    using Sound = server::Wire::PlayerSound;
    const auto& attacker = group[0];
    const auto& target = group[1];
    const auto* impulse = group.size() > 2 && group[2].kind == TraceKind::player_impulse ? &group[2] : nullptr;
    group = group.subspan(impulse ? 3 : 2);
    while (!group.empty() && group.front().kind != TraceKind::player_attack &&
           group.front().kind != TraceKind::command_applied && group.front().kind != TraceKind::command_rejected)
        group = group.subspan(1);
    const auto next = [&](std::uint64_t kind) {
        return group.size() >= 2 && group[0].kind == TraceKind::player_attack && group[0].c == attacker.c &&
               group[1].kind == TraceKind::player_strike && (group[1].c & kind);
    };
    const auto reflect = [&] {
        while (next(strike::thorns) && group[0].a == target.a && group[0].b == target.b)
            avatar_strike(group, out);
    };
    const auto from = online_.find({attacker.a, attacker.b});
    const auto to = online_.find({target.a, target.b});
    const auto* actor = from == online_.end() || players_.at(from->second).dimension != attacker.dimension ?
        nullptr : &players_.at(from->second);
    const auto sound = [&](const Player& p, Sound kind, bool self, float volume = 1) {
        auto clients = nearby(p.position, 16, p.dimension);
        if (!self) std::erase(clients, p.id);
        if (clients.empty()) return;
        const float pitch = kind == Sound::hurt || kind == Sound::death ? server::voice_pitch(animal_sound_state_) : 1;
        out.send(clients, out.share(wire_.player_sound(kind, p.position, volume, pitch, static_cast<std::int64_t>(sound_seed_++))));
    };
    const auto has = [&](std::uint64_t bit) { return bool(target.c & bit); };
    const bool blocked = has(strike::blocked), disabled = has(strike::disabled);
    const bool thorns = has(strike::thorns), fresh = has(strike::fresh);
    const bool primary = !thorns && !has(strike::secondary);
    const auto sweep = [&] {
        if (!primary || !has(strike::sweep) || !has(strike::hit)) return;
        while (next(strike::secondary)) avatar_strike(group, out);
        if (actor) {
            sound(*actor, Sound::attack_sweep, true);
            const auto angle = actor->yaw * std::numbers::pi / 180.0;
            const Vec3 origin{actor->position.x - std::sin(angle), actor->position.y + 0.9, actor->position.z + std::cos(angle)};
            out.send(nearby(origin, 32, actor->dimension), out.share(wire_.particles(server::Wire::Particle::sweep_attack, origin,
                                                       {-std::sin(angle), 0, std::cos(angle)}, 0, 0)));
        }
    };
    // The impact group is committed before a later disconnect can
    // remove its target. Other victims still need sweeps and reflections.
    if (to == online_.end() || players_.at(to->second).dimension != attacker.dimension) {
        sweep();
        if (!thorns) reflect();
        return;
    }
    const auto& victim = players_.at(to->second);
    const auto number = [&](net::ConnId observer, const Player& p) {
        if (observer == p.id) return p.number;
        const auto& others = clients_.at(observer).others;
        const auto it = others.find(p.id);
        return it == others.end() ? -1 : it->second;
    };
    const auto audience = [&](auto send) {
        send(victim.id, victim.number);
        const auto viewers = followers_.find(victim.id);
        if (viewers != followers_.end())
            for (const auto id : viewers->second) send(id, number(id, victim));
    };
    if (actor && has(strike::sprint)) sound(*actor, Sound::attack_knockback, true);
    if (blocked) {
        if (disabled) {
            auto& a = AvatarView::of(clients_.at(victim.id).avatar);
            if (bundle_.rules->id == portal_rules && config_.chunk_projection == ChunkProjection::current) {
                auto group = a.use && a.use->shield ? ItemCooldown::key(a.use->stack) : std::string("minecraft:shield");
                a.cooldowns.start(victim.id, {std::move(group), 100}, wire_, out);
            } else {
                a.shield_wait = 100;
                out.send(victim.id, wire_.cooldown("minecraft:shield", 100));
            }
            a.use.reset();
            a.released = a.data.living = a.data.living.value_or(0) & 2;
        }
        if (has(strike::unnoticed)) {
            // The shield only wears.
        } else if (bundle_.protocol >= 772) {
            sound(victim, disabled ? Sound::shield_break : Sound::shield_block, true, disabled ? 0.8f : 1);
        } else {
            audience([&](auto id, int n) {
                if (disabled) out.send(id, wire_.entity_event(n, 30));
                out.send(id, wire_.entity_event(n, 29));
            });
        }
    }
    if (!blocked && has(strike::hit)) combat_damage(victim, out, true);
    const auto harm = thorns ? gameplay::Harm::thorns :
                      has(strike::player_smash) ? gameplay::Harm::mace_smash : gameplay::Harm::player_attack;
    if (fresh || (disabled && bundle_.protocol >= 772)) {
        const auto type = gameplay::player::damage_type(harm);
        const auto& registry = config_.data ? config_.data->registries : *server::synced_registries(bundle_.protocol);
        const auto key = config_.data || bundle_.rules->id == portal_rules ?
            server::registry_index(registry, "minecraft:damage_type", type).value_or(0) : 0;
        audience([&](auto id, int n) {
            const auto cause = actor ? number(id, *actor) : -1;
            out.send(id, wire_.damage_event(n, key, cause, cause));
        });
    }
    if (actor && fresh) {
        const auto angle = gameplay::damage::hurt_angle(actor->position.x - victim.position.x,
                                                       actor->position.z - victim.position.z, victim.yaw);
        out.send(victim.id, wire_.hurt_animation(victim.number, angle));
    }
    if (fresh || (blocked && !has(strike::unnoticed))) {
        const bool later = thorns && bundle_.protocol >= 772;
        sound(victim, has(strike::killed) ? Sound::death : thorns && !later ? Sound::thorns_hit : Sound::hurt, false);
        if (later) sound(victim, Sound::thorns_hit, true);
    }
    if (has(strike::killed)) avatar_death(victim, harm, false, actor, out);
    sweep();
    if (impulse) {
        const Vec3 velocity{bits_double(impulse->a), bits_double(impulse->b), bits_double(impulse->c)};
        auto& a = AvatarView::of(clients_.at(victim.id).avatar);
        if (!blocked && fresh && velocity.y > 0) a.lifted = true;
        if (primary && !blocked && fresh) {
            out.send(victim.id, wire_.entity_motion(victim.number, velocity));
            a.impulse = Vec3{0, -0.0784, 0};
        } else {
            a.impulse = velocity;
            a.hurt_velocity = !blocked && fresh;
        }
    }
    if (!actor || !primary) {
        if (!thorns) reflect();
        return;
    }
    if (!has(strike::hit)) {
        sound(*actor, Sound::attack_nodamage, true);
        return;
    }
    if (!has(strike::sweep)) {
        sound(*actor, has(strike::critical) ? Sound::attack_crit :
                      has(strike::strong) ? Sound::attack_strong : Sound::attack_weak, true);
    }
    if (has(strike::critical) || has(strike::enchanted)) {
        audience([&](auto id, int n) {
            if (has(strike::critical)) out.send(id, wire_.animate(n, 4));
            if (has(strike::enchanted)) out.send(id, wire_.animate(n, 5));
        });
    }
    reflect();
    if (const auto count = static_cast<int>(target.c >> 32); count > 0) {
        auto middle = victim.position;
        middle.y += 0.9;
        out.send(nearby(middle, 32, victim.dimension), out.share(wire_.particles(server::Wire::Particle::damage_indicator, middle,
                                                    {0.1, 0, 0.1}, 0.2f, count)));
    }
}
} // namespace circuit::view
