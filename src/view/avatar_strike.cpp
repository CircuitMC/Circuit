// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar.hpp"
#include "sessions.hpp"
#include "../server/server_data.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::view {
using namespace contracts;

// A strike has two identities, each with its own observer-local number.
// An observer need not have both entities in its tracking set.
void Sessions::avatar_strike(const TraceRecord& attacker, const TraceRecord& target,
                             const TraceRecord* impulse, net::Outbox& out) {
    using Sound = server::Wire::PlayerSound;
    const auto from = online_.find({attacker.a, attacker.b});
    const auto to = online_.find({target.a, target.b});
    if (to == online_.end()) return;
    const auto& victim = players_.at(to->second);
    const auto* actor = from == online_.end() ? nullptr : &players_.at(from->second);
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
    const auto sound = [&](const Player& p, Sound kind, bool self, float volume = 1) {
        auto clients = nearby(p.position, 16);
        if (!self) std::erase(clients, p.id);
        if (!clients.empty()) out.send(clients, out.share(wire_.player_sound(kind, p.position, volume, 1, static_cast<std::int64_t>(sound_seed_++))));
    };
    const auto has = [&](std::uint64_t bit) { return bool(target.c & bit); };
    const bool blocked = has(strike::blocked), disabled = has(strike::disabled);
    const bool thorns = has(strike::thorns), fresh = has(strike::fresh);
    const bool primary = !thorns && !has(strike::secondary);
    if (actor && has(strike::sprint)) sound(*actor, Sound::attack_knockback, true);
    if (blocked) {
        if (disabled) {
            auto& a = AvatarView::of(clients_.at(victim.id).avatar);
            a.shield_wait = 100;
            a.use.reset();
            out.send(victim.id, wire_.cooldown("minecraft:shield", 100));
        }
        if (bundle_.protocol >= 772) {
            sound(victim, disabled ? Sound::shield_break : Sound::shield_block, true, disabled ? 0.8f : 1);
        } else {
            audience([&](auto id, int n) {
                if (disabled) out.send(id, wire_.entity_event(n, 30));
                out.send(id, wire_.entity_event(n, 29));
            });
        }
    }
    if (fresh || (disabled && bundle_.protocol >= 772)) {
        const auto type = thorns ? "minecraft:thorns" : "minecraft:player_attack";
        const auto key = config_.data ? server::registry_index(config_.data->registries, "minecraft:damage_type", type).value_or(0) : 0;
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
    if (fresh || blocked) sound(victim, has(strike::killed) ? Sound::death : thorns ? Sound::thorns_hit : Sound::hurt, false);
    if (impulse) {
        const Vec3 velocity{bits_double(impulse->a), bits_double(impulse->b), bits_double(impulse->c)};
        auto& a = AvatarView::of(clients_.at(victim.id).avatar);
        if (primary && !blocked) {
            out.send(victim.id, wire_.entity_motion(victim.number, velocity));
            a.impulse = Vec3{0, -0.0784, 0};
        } else {
            a.impulse = velocity;
            a.hurt_velocity = !blocked && fresh;
        }
    }
    if (!actor || !primary) return;
    if (!has(strike::hit)) {
        sound(*actor, Sound::attack_nodamage, true);
        return;
    }
    if (has(strike::sprint)) clients_.at(actor->id).sprinting = false;
    if (has(strike::sweep)) {
        sound(*actor, Sound::attack_sweep, true);
        const auto angle = actor->yaw * std::numbers::pi / 180.0;
        const Vec3 origin{actor->position.x - std::sin(angle), actor->position.y + 0.9, actor->position.z + std::cos(angle)};
        out.send(nearby(origin, 32), out.share(wire_.particles(server::Wire::Particle::sweep_attack, origin,
                                                   {-std::sin(angle), 0, std::cos(angle)}, 0, 0)));
    } else {
        sound(*actor, has(strike::critical) ? Sound::attack_crit :
                      has(strike::strong) ? Sound::attack_strong : Sound::attack_weak, true);
    }
    if (has(strike::critical) || has(strike::enchanted)) {
        audience([&](auto id, int n) {
            if (has(strike::critical)) out.send(id, wire_.animate(n, 4));
            if (has(strike::enchanted)) out.send(id, wire_.animate(n, 5));
        });
    }
    if (const auto count = static_cast<int>(target.c >> 32); count > 0) {
        auto middle = victim.position;
        middle.y += 0.9;
        out.send(nearby(middle, 32), out.share(wire_.particles(server::Wire::Particle::damage_indicator, middle,
                                                    {0.1, 0, 0.1}, 0.2f, count)));
    }
}
} // namespace circuit::view
