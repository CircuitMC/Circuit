// SPDX-License-Identifier: AGPL-3.0-only
#include "marine.hpp"
#include "guardians.hpp"
#include "focus.hpp"
#include "creeper_hit.hpp"
#include "hostile.hpp"
#include "internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::guardians {
using namespace contracts;

namespace {
void curse(RuleContext& ctx, const Entity& guardian) {
    const auto effect = effects::id("mining_fatigue").value();
    for (const auto& p : ctx.presences()) {
        const auto* user = ctx.peek_player(p.player);
        if (p.spectator || !user || !user->avatar) continue;
        const auto& person = *user->avatar;
        if (!survival_like(person.game_mode) || person.living.dead || person.awaiting_credits ||
            person.dimension != ctx.dimension() || person.position != p.position) continue;
        const auto x = p.position.x - guardian.position.x, y = p.position.y - guardian.position.y,
                   z = p.position.z - guardian.position.z;
        if (x*x + y*y + z*z >= 2500.) continue;
        const auto& active = person.living.effects;
        const auto prior = std::ranges::find(active, effect, &effects::Effect::id);
        const bool added = prior == active.end();
        if (!added) {
            const auto& top = prior->levels.front();
            if (top.amplifier >= 2 && (top.duration < 0 || top.duration >= 1200)) continue;
        }
        auto& life = ctx.player(p.player).avatar->living;
        if (!living::give(life, effect, {2, 6000})) continue;
        const auto& top = std::ranges::find(life.effects, effect, &effects::Effect::id)->levels.front();
        const auto bits = splash_effect::pack(effect, top.amplifier, top.duration, top.ambient,
                                             top.particles, top.icon, added);
        const auto pos = block_of(p.position);
        ctx.record(TraceKind::elder_curse, pos, p.player.hi, p.player.lo, !guardian.mob().silent);
        ctx.record(TraceKind::player_splash_effect, pos, p.player.hi, p.player.lo, bits);
    }
}
} // namespace

void turn(RuleContext& ctx, EntityId id) {
    auto& actor = *ctx.entity(id);
    auto& m = actor.mob();
    const bool elder = actor.kind == EntityKind::elder_guardian;
    if (elder) {
        auto& home = std::get<ElderHome>(m.edit_equipped().profile.data);
        if (!home.center) home = {block_of(actor.position), 16};
        if ((actor.tick_count + id.value) % 1200 == 0) curse(ctx, actor);
    }
    auto& aim = m.edit_equipped().aim.edit();
    auto& delay = aim.delay[0];
    auto random = own_random(actor);
    const bool search = !delay && (!random.next_int(10) || m.activity.target != PlayerKey{});
    keep_random(actor, random);
    const auto target = focus::select(ctx, actor, aim.target[0], 16., search);
    if (!target) {
        aim.target[0] = {};
        delay = 0;
        m.activity.target = {};
        m.victim = {};
        return;
    }
    aim.swimming = false;
    focus::look(actor, *target, ground_body(actor).eyes);
    m.yaw = m.head_yaw;
    const auto duration = elder ? 60 : 80;
    if (target->identity != aim.target[0] || !delay) {
        aim.target[0] = target->identity;
        delay = duration + 10;
    }
    --delay;
    if (delay == duration && !m.silent) ctx.record(TraceKind::guardian_charge, block_of(actor.position), id.value);
    if (delay) return;
    aim.target[0] = {};
    m.activity.target = {};
    m.victim = {};
    // These are two contacts within one hurt window. Armor reduces
    // the physical excess, while the first pulse is indirect magic.
    const Entity source = actor;
    const float magic = 1.f + (ctx.difficulty() == 3 ? 2.f : 0.f) + (elder ? 2.f : 0.f);
    if (target->identity.player) {
        const auto player = target->identity.identity;
        fire(ctx, source, player, magic, Harm::guardian_ray);
        fire(ctx, source, player, elder ? 8.f : 6.f, Harm::mob_attack);
    } else {
        const auto victim = target->actor;
        expose_hostile_mob(ctx, victim, TraceKind::animal_magic_hurt, magic, 0, &source);
        if (const auto* prey = ctx.peek_entity(victim); prey && prey->mob().health > 0.f)
            (void)marine::bite(ctx, source, *prey, elder ? 8.f : 6.f);
    }
}

void retaliate(RuleContext& ctx, const Entity& actor, PlayerKey player) {
    if (!aquatic(actor.kind) || actor.mob().equipped().aim.read().swimming) return;
    fire(ctx, actor, player, 2.f, Harm::thorns);
}

void swim(RuleContext& ctx, Entity& actor, Vec3& v, bool submerged) {
    auto& m = actor.mob();
    if (m.no_ai) return;
    auto& aim = m.edit_equipped().aim.edit();
    auto r = own_random(actor);
    if (!submerged) {
        aim.swimming = false;
        if (actor.on_ground) {
            v.y += .5;
            v.x += (r.next_float() * 2.f - 1.f) * .4f;
            v.z += (r.next_float() * 2.f - 1.f) * .4f;
            m.yaw = r.next_float() * 360.f;
            if (!m.silent) ctx.record(TraceKind::guardian_flop, block_of(actor.position), actor.id.value, actor.kind == EntityKind::elder_guardian);
        }
    } else if (aim.target[0]) {
        aim.swimming = false;
    } else {
        if (aim.swimming && (!r.next_int(45) || std::hypot(v.x, v.z) < .001)) aim.swimming = false;
        if (!aim.swimming && !r.next_int(40)) {
            m.head_yaw = m.yaw = r.next_float() * 360.f;
            m.pitch = r.next_float() * 50.f - 25.f;
            aim.swimming = true;
        }
        if (actor.kind == EntityKind::elder_guardian) {
            const auto& home = std::get<ElderHome>(m.equipped().profile.data);
            if (home.center) {
                const auto x = home.center->x + .5 - actor.position.x;
                const auto y = home.center->y - actor.position.y;
                const auto z = home.center->z + .5 - actor.position.z;
                if (std::hypot(x, y, z) > home.radius) {
                    m.yaw = m.head_yaw = static_cast<float>(std::atan2(-x, z) * 180. / std::numbers::pi);
                    m.pitch = static_cast<float>(-std::atan2(y, std::hypot(x, z)) * 180. / std::numbers::pi);
                    aim.swimming = true;
                }
            }
        }
        if (aim.swimming) {
            const auto angle = m.yaw * std::numbers::pi / 180.;
            const auto speed = ground_body(actor).speed * .05;
            v.x -= std::sin(angle) * speed;
            v.z += std::cos(angle) * speed;
            v.y -= std::sin(m.pitch * std::numbers::pi / 180.) * speed;
        }
    }
    keep_random(actor, r);
}
} // namespace circuit::gameplay::detail::guardians
