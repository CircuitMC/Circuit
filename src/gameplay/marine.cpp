// SPDX-License-Identifier: AGPL-3.0-only
#include "criteria.hpp"
#include "marine.hpp"
#include <circuit/gameplay/player.hpp>
#include "cow_breeding.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include "creeper_hit.hpp"
#include "focus.hpp"
#include "guardians.hpp"
#include "internal.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::marine {
using namespace contracts;
using namespace contracts::wildlife;

void attacked(Entity& body, float lost) {
    const auto kind = body.kind;
    if (!swimmer(kind) || lost <= 0) return;
    auto& m = body.mob();
    auto& p = m.edit_equipped().profile;
    if (kind == EntityKind::glow_squid) as<GlowSquid>(p).dark_ticks = 100;
    if (kind != EntityKind::axolotl || m.no_ai || !m.health) return;
    auto& creature = as<Axolotl>(p);
    if (creature.playing) return;
    auto r = own_random(body);
    const bool feign = r.next_int(3) == 0 && (r.next_int(3) < lost || m.health < 7.f);
    keep_random(body, r);
    if (!feign) return;
    creature.playing = 200;
    creature.hunting = 2400;
    m.victim = {};
    LivingState life;
    life.effects = body.animal_effects();
    living::give(life, effects::id("regeneration").value(), {0, 200});
    if (!body.set_splash_effects(std::move(life.effects))) throw std::logic_error("invalid play-dead recovery");
}

// Returning an intermediate goal keeps the dolphin near the surface even
// when the locate offset of the structure is at the bottom of the world.
std::optional<Vec3> guide(RuleContext& ctx, Entity& actor) {
    auto& d = as<Dolphin>(actor.mob().edit_equipped().profile);
    const auto pos = actor.position;
    if (actor.air < 140 || !water_at(ctx, entity_box(actor)).inside) return {};
    if (d.fed) {
        if (d.treasure == BlockPos{}) {
            const auto at = ctx.dolphin_site(block_of(pos));
            if (!at) {
                d.fed = false;
                return {};
            }
            d.treasure = *at;
        }
        const auto dx = d.treasure.x + .5 - pos.x;
        const auto dz = d.treasure.z + .5 - pos.z;
        const auto distance = std::hypot(dx, dz);
        if (distance <= 4.) {
            d.fed = false;
            d.treasure = {};
            return {};
        }
        const auto scale = std::min(1., 6. / distance);
        for (double lift : {0., 1., -1., 2., -2.}) {
            const Vec3 goal{pos.x + dx * scale, pos.y + lift, pos.z + dz * scale};
            if (holds_water_fluid(ctx.block(block_of(goal)))) return goal;
        }
        return Vec3{pos.x + dx / distance, pos.y, pos.z + dz / distance};
    }
    PlayerKey best{};
    std::optional<Vec3> goal;
    double nearest = 100.;
    for (const auto& user : ctx.presences()) {
        if (user.spectator) continue;
        const auto* inventory = ctx.peek_player(user.player);
        if (!inventory || !inventory->avatar || inventory->avatar->living.dead || inventory->avatar->awaiting_credits ||
            inventory->avatar->dimension != ctx.dimension() || !inventory->avatar->sprinting) continue;
        const auto point = user.position;
        const auto dist = std::hypot(point.x - pos.x, point.y - pos.y, point.z - pos.z);
        if (dist > 10. || dist >= nearest ||
            !water_at(ctx, player::body(point, ctx.player_pose(user.player))).inside) continue;
        goal = point;
        best = user.player;
        nearest = dist;
    }
    if (!goal) return {};
    auto& person = ctx.player(best).avatar->living;
    const auto grace = effects::id("dolphins_grace").value();
    const auto before = std::ranges::find(person.effects, grace, &effects::Effect::id);
    const bool added = before == person.effects.end();
    if ((added || (before->levels.front().duration >= 0 && before->levels.front().duration < 40)) &&
        living::give(person, grace, {0, 100})) {
        const auto& top = std::ranges::find(person.effects, grace, &effects::Effect::id)->levels.front();
        const auto bits = splash_effect::pack(grace, top.amplifier, top.duration, top.ambient,
                                             top.particles, top.icon, added);
        ctx.record(TraceKind::player_splash_effect, block_of(*goal), best.hi, best.lo, bits);
    }
    return nearest < 2.5 ? pos : *goal;
}

// A player who kills what an axolotl hunts, and is within twenty blocks of
// it, gets a hundred more ticks of regeneration, up to 2400, and loses mining
// fatigue (probe progress/event_facts).
void thank_helper(RuleContext& ctx, const Entity& actor) {
    const auto& prey = actor.mob().victim;
    if (prey == entity::Uuid{}) return;
    const auto id = ctx.reserved_actor(prey);
    const auto* body = id.value ? ctx.peek_entity(id) : nullptr;
    if (!body || animal::accepts_arrow(*body)) return;
    const auto killer = body->animal_attacker();
    if (!killer.player || body->tick_count - static_cast<std::uint32_t>(killer.player_stamp) > 2) return;
    const auto who = ctx.presence_of(killer.owner);
    if (!who || who->spectator || !entity_box(actor).inflate(20., 20., 20.).intersects(player::body(who->position))) return;
    auto& inv = ctx.player(killer.owner);
    if (!inv.avatar || inv.avatar->living.dead) return;
    auto& life = inv.avatar->living;
    const auto regeneration = effects::id("regeneration").value(), fatigue = effects::id("mining_fatigue").value();
    const auto now = std::ranges::find(life.effects, regeneration, &effects::Effect::id);
    const auto level = now == life.effects.end() ? effects::Level{0, 0} : now->levels.front();
    std::erase_if(life.effects, [fatigue](const auto& e) { return e.id == fatigue; });
    if (level.duration < 0) return;
    constexpr std::int32_t bonus = 100, limit = 2400;
    living::give(life, regeneration, {0, std::min(level.duration, limit - bonus) + bonus});
    if (level.amplifier) return;
    ctx.credit(killer.owner, {.trigger = "minecraft:effects_changed", .actors = {criteria::describe(actor, "source")}});
}

std::optional<Vec3> hunt(RuleContext& ctx, Entity& actor) {
    if (actor.kind == EntityKind::dolphin) return guide(ctx, actor);
    const auto kind = actor.kind;
    if (kind != EntityKind::frog && kind != EntityKind::axolotl) return {};
    auto& m = actor.mob();
    auto& p = m.edit_equipped().profile;
    const bool frog = kind == EntityKind::frog;
    auto* amphibian = frog ? nullptr : &as<Axolotl>(p);
    auto* adult = frog ? &as<Frog>(p) : nullptr;
    if (m.activity.attack_delay) --m.activity.attack_delay;
    const auto cancel = [&] {
        if (amphibian && amphibian->hunting < 0 && m.victim != entity::Uuid{}) amphibian->hunting = 2400;
        if (adult) adult->tongue = 0;
        m.victim = {};
    };
    if (amphibian && amphibian->playing) {
        cancel();
        return actor.position;
    }
    if (p.love || p.age < 0 || (adult && adult->pregnant)) {
        cancel();
        return {};
    }
    const bool search = ((actor.id.value + actor.tick_count) % 10 == 0);
    if (amphibian) thank_helper(ctx, actor);
    const AimTarget last{{m.victim.high, m.victim.low}, false};
    const auto target = focus::select(ctx, actor, last, frog ? 10. : 8., search);
    if (!target) {
        cancel();
        return {};
    }
    const auto* victim = ctx.peek_entity(target->actor);
    if (!victim) {
        cancel();
        return {};
    }
    if (adult && victim->uuid != m.victim) adult->tongue = 0;
    m.victim = victim->uuid;
    focus::look(actor, *target, ground_body(actor).eyes);
    if (target->square > (frog ? 3.0625 : 2.25)) return target->feet;
    const Vec3 stop = actor.position;
    if (m.activity.attack_delay) return stop;
    if (adult) {
        if (!adult->tongue) {
            adult->tongue = 6;
            if (!m.silent) ctx.record(TraceKind::frog_tongue, block_of(stop), actor.id.value, target->actor.value);
        }
        if (--adult->tongue) {
            auto& prey = *ctx.entity(target->actor);
            prey.velocity = {(stop.x - prey.position.x) * .3, (stop.y - prey.position.y) * .3,
                             (stop.z - prey.position.z) * .3};
            return stop;
        }
    }
    m.activity.attack_delay = 20;
    const auto id = actor.id;
    const auto prey = target->actor;
    const auto magma = frog && victim->kind == EntityKind::magma_cube;
    const auto thorns = guardians::aquatic(victim->kind) && !victim->mob().equipped().aim.read().swimming;
    const auto color = adult ? adult->variant : 0;
    const auto where = victim->position;
    if (!m.silent) ctx.record(frog ? TraceKind::frog_swallow : TraceKind::axolotl_attack, block_of(stop), id.value);
    const Entity source = actor;
    if (!bite(ctx, source, *victim, frog ? 10.f : 2.f)) return stop;
    const auto* survivor = ctx.peek_entity(prey);
    if (!survivor || !animal::accepts_arrow(*survivor)) {
        auto& current = ctx.entity(id)->mob();
        current.victim = {};
        if (!frog) as<Axolotl>(current.edit_equipped().profile).hunting = 2400;
        if (magma && ctx.game_rule("doMobLoot") && ctx.final_ids() && ctx.can_spawn_linked(1)) {
            constexpr std::array light{items::verdant_froglight, items::ochre_froglight, items::pearlescent_froglight};
            const auto vx = ctx.random_double() * .2 - .1;
            const auto vz = ctx.random_double() * .2 - .1;
            spawn_dropped(ctx, block_of(where), where, {vx, .2, vz}, {light[color], 1}, 10);
        }
    }
    if (thorns && survivor) {
        const Entity defender = *ctx.peek_entity(prey);
        (void)bite(ctx, defender, *ctx.peek_entity(id), 2.f);
    }
    return stop;
}

bool glides(EntityKind kind, bool wet) {
    if (wet) return swimmer(kind);
    return kind == EntityKind::dolphin || kind == EntityKind::tadpole ||
           kind == EntityKind::squid || kind == EntityKind::glow_squid;
}

void steer(RuleContext& ctx, Entity& actor, Vec3& v, bool wet, std::optional<Vec3> goal) {
    auto& m = actor.mob();
    if (m.no_ai) return;
    const auto kind = actor.kind;
    const bool dolphin = kind == EntityKind::dolphin;
    const bool squid = kind == EntityKind::squid || kind == EntityKind::glow_squid;
    const auto& p = m.equipped().profile;
    const auto pos = actor.position;
    auto r = own_random(actor);
    if (!wet) {
        if (actor.on_ground && !squid) {
            v.y = dolphin ? .5 : .4;
            const double scale = dolphin ? .2 : .05;
            v.x += scale * (r.next_float() * 2.f - 1.f);
            v.z += scale * (r.next_float() * 2.f - 1.f);
            m.yaw = m.head_yaw = r.next_float() * 360.f;
            if (!m.silent) ctx.record(dolphin ? TraceKind::dolphin_jump : TraceKind::tadpole_flop,
                                      block_of(pos), actor.id.value);
            keep_random(actor, r);
        }
        return;
    }
    if (kind == EntityKind::axolotl && as<Axolotl>(p).playing) {
        v.x *= .2;
        v.z *= .2;
        v.y = -.02;
        return;
    }
    if (dolphin && actor.air < 140) {
        for (int i = 1; i <= 8; ++i) {
            const Vec3 cell{pos.x, pos.y + i, pos.z};
            if (!ctx.world().contains_position_y(cell.y)) break;
            if (ctx.block(block_of(cell)).is_air()) {
                goal = cell;
                break;
            }
        }
    }
    constexpr double rad = std::numbers::pi / 180.;
    if (goal) {
        const auto dx = goal->x - pos.x, dy = goal->y - pos.y, dz = goal->z - pos.z;
        const auto distance = std::hypot(dx, dy, dz);
        if (distance < .15) {
            v.x *= .4;
            v.z *= .4;
            v.y *= .4;
            return;
        }
        m.yaw = m.head_yaw = static_cast<float>(std::atan2(-dx, dz) / rad);
        m.pitch = static_cast<float>(-std::atan2(dy, std::hypot(dx, dz)) / rad);
    } else {
        const bool pick = actor.tick_count == 1 || !r.next_int(squid ? 50 : 65);
        const bool blocked = actor.tick_count % 10 == 0 && std::hypot(v.x, v.z) < .003;
        if (pick || blocked) {
            m.yaw = m.head_yaw = r.next_float() * 360.f;
            m.pitch = (r.next_float() - .5f) * 55.f;
        }
        keep_random(actor, r);
    }
    const auto pitch = m.pitch * rad, yaw = m.yaw * rad;
    auto speed = dolphin ? .045 : kind == EntityKind::tadpole ? .009 : kind == EntityKind::turtle ? .012 : .018;
    if (squid) speed = .018 * std::max(0., std::sin(actor.tick_count * .24));
    else if (!goal) speed *= .55;
    v.x -= std::sin(yaw) * std::cos(pitch) * speed;
    v.y -= std::sin(pitch) * speed;
    v.z += std::cos(yaw) * std::cos(pitch) * speed;
}
} // namespace circuit::gameplay::detail::marine
