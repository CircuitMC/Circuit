// SPDX-License-Identifier: AGPL-3.0-only
#include "animal_attacker.hpp"
#include "animal_resistance.hpp"
#include "endermite.hpp"
#include "animal_impact.hpp"
#include "fall.hpp"
#include <circuit/contracts/animal_health.hpp>
#include <circuit/gameplay/damage.hpp>
#include <circuit/gameplay/animal_motion.hpp>
#include "block_ray.hpp"
#include "entity_bearing.hpp"
#include "ground_path.hpp"
#include "internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace circuit::gameplay::detail {
namespace {
using contracts::Vec3;

animal::GroundView walking_surface(RuleContext& ctx) {
    using animal::GroundCell;
    return {ctx.world(), [&ctx](contracts::ChunkPos chunk) { return ctx.chunk_generation(chunk).has_value(); },
            [&ctx](BlockPos p) {
                const auto state = ctx.block(p);
                if (state.is_unloaded()) return GroundCell::unknown;
                if (state.is_air() || is_plate(state.type())) return GroundCell::open;
                const auto boxes = physics::collision_boxes(state, ctx.bundle().schema.content_release);
                if (boxes.size() == 1) {
                    const auto& b = boxes.front();
                    if (b.min_x == 0 && b.min_y == 0 && b.min_z == 0 &&
                        b.max_x == 1 && b.max_y == 1 && b.max_z == 1) return GroundCell::solid;
                }
                return GroundCell::barrier;
            }};
}

void pursue_player(RuleContext& ctx, Entity& e, Vec3& speed) {
    auto& m = e.endermite();
    auto& a = m.activity;
    const auto target = ctx.presence_of(a.target);
    if (!target || !e.on_ground) return;
    const auto from = contracts::block_of(e.position);
    const auto goal = contracts::block_of(target->position);
    if (from == goal) {
        a.waypoint = 0;
        return;
    }
    // Limit dry-ground routing to nearby, already loaded support.
    const auto map = walking_surface(ctx);
    const auto& size = *entity_descriptor(e.kind);
    const animal::GroundLimits limits{{static_cast<float>(size.width), static_cast<float>(size.height)}, 1, 3, 16, 384};
    BlockPos step{};
    if (a.waypoint) {
        const auto code = a.waypoint - 1;
        step = {from.x + code % 3 - 1, from.y, from.z + code / 3 - 1};
        if (step == from || animal::ground_path(map, limits, from, step).end != animal::PathEnd::reached)
            a.waypoint = 0;
    }
    if (!a.waypoint) {
        const auto path = animal::ground_path(map, limits, from, goal);
        if (path.nodes.size() < 2) return;
        step = path.nodes[1];
        if (step.y == from.y)
            a.waypoint = static_cast<std::uint8_t>((step.z - from.z + 1) * 3 + step.x - from.x + 2);
    }
    const double dx = step.x + .5 - e.position.x, dz = step.z + .5 - e.position.z;
    constexpr double degrees = 180.f / std::numbers::pi_v<float>;
    const auto desired = static_cast<float>(entity_bearing(dx, dz) * degrees) - 90.f;
    auto delta = std::fmod(desired - m.yaw, 360.f);
    if (delta >= 180) delta -= 360;
    if (delta < -180) delta += 360;
    m.yaw = std::fmod(m.yaw + std::clamp(delta, -90.f, 90.f), 360.f);
    if (m.yaw < 0) m.yaw += 360;
    const float angle = m.yaw * (std::numbers::pi_v<float> / 180.f);
    // Subtracting the previous speed from each straight approach gives
    // .06125 on 769 and .0625 on 772. The speed attribute is .25 on both.
    const auto effects = AnimalMotionEffects::read(e.animal_effects());
    const auto attribute = effects.movement_speed(.25f);
    const float forward = std::min(1.f, ctx.bundle().protocol == 769 ? attribute * .98f : attribute);
    const double thrust = static_cast<double>(forward) * attribute;
    speed.x -= thrust * table_sin(angle);
    speed.z += thrust * table_cos(angle);
    if (step.y > from.y && dx * dx + dz * dz < 1.) speed.y = effects.jump_velocity();
}

bool sense_endermite(RuleContext& ctx, Entity& e) {
    auto& m = e.endermite();
    auto& a = m.activity;
    if (a.attack_delay) --a.attack_delay;
    const auto square = [](double x) { return x * x; };
    double nearest = std::numeric_limits<double>::infinity();
    double best = square(16.);
    std::optional<Presence> focus;
    bool seen{};
    const auto eye = [&](const Presence& p) {
        const auto pose = ctx.player_pose(p.player);
        return Vec3{p.position.x, p.position.y + (pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f), p.position.z};
    };
    // The measured pitch on a nine-block level approach corresponds to
    // an eye about .13 above the feet. A solid glass wall cuts the ray.
    const Vec3 start{e.position.x, e.position.y + .13f, e.position.z};
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const double distance = square(p.position.x - e.position.x) + square(p.position.y - e.position.y) +
                                square(p.position.z - e.position.z);
        nearest = std::min(nearest, distance);
        if (distance > best || (a.target != contracts::PlayerKey{} && p.player != a.target)) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar) continue;
        const auto& player = *inv->avatar;
        if (!survival_like(player.game_mode) || player.dimension != ctx.dimension() || player.living.dead ||
            player.living.health <= 0 || player.awaiting_credits || player.position != p.position) continue;
        const bool clear = !detail::first_block(ctx, start, eye(p), detail::RayPurpose::item);
        if (!clear && a.target == contracts::PlayerKey{}) continue;
        if (focus && distance == best && p.player > focus->player) continue;
        focus = p;
        seen = clear;
        best = distance;
    }
    if (std::isfinite(nearest) && nearest > square(128.)) return false;
    if (nearest <= square(32.)) a.idle_ticks = 0;
    else if (std::isfinite(nearest) && a.idle_ticks < 601) ++a.idle_ticks;
    if (!focus || (!seen && a.unseen == 60)) {
        a.target = {};
        a.unseen = a.waypoint = a.search_delay = 0;
        return true;
    }
    if (a.target == contracts::PlayerKey{}) {
        // Acquisition varied across identical trials. Circuit samples the
        // saved private stream and never advances the level's random.
        if (a.search_delay) {
            --a.search_delay;
            return true;
        }
        auto random = detail::own_random(e);
        const bool acquire = random.next_int(10) == 0;
        detail::keep_random(e, random);
        if (!acquire) {
            a.search_delay = 1;
            return true;
        }
        a.target = focus->player;
    }
    if (!seen) {
        ++a.unseen;
        return true;
    }
    a.unseen = 0;
    const auto to = eye(*focus);
    const double dx = to.x - start.x, dz = to.z - start.z;
    m.head_yaw = detail::arrow_angle(dx, dz) - 90.f;
    m.pitch = std::clamp(-detail::arrow_angle(std::hypot(dx, dz), to.y - start.y), -30.f, 30.f);
    // With the player at X=1.5, both releases hit at 2.8282856634137614
    // and miss at the next double. Expand each horizontal face after
    // applying the observed single-precision widths of both bodies.
    constexpr double reach = 0.8282856485126004;
    if (!a.attack_delay) {
        const auto shape = player::body({}, ctx.player_pose(focus->player));
        const auto box = physics::box_at(focus->position, static_cast<float>(shape.max_x - shape.min_x),
                                         static_cast<float>(shape.max_y - shape.min_y));
        if (!detail::entity_box(e).inflate(reach, 0, reach).intersects(box)) return true;
        a.attack_delay = 20;
        detail::endermite_bite(ctx, e, focus->player);
    }
    return true;
}

void advance_magic(RuleContext& ctx, Entity& e) {
    auto active = e.animal_effects();
    auto& m = e.endermite();
    for (auto it = active.begin(); it != active.end();) {
        const auto& level = it->levels.front();
        const auto time = level.duration == effects::infinite
            ? static_cast<std::int32_t>(e.tick_count % 0x7fffffff) : level.duration;
        if (m.health && effects::acts(it->id, time, level.amplifier)) {
            if (it->id == 9) m.health = std::min(8.f, m.health + 1.f);
            else if (it->id == 19 || (it->id == 18 && m.health > 1)) {
                const auto before = m.health;
                const auto prior = m.hurt_time ? prior_impact(e) : 0.f;
                if (prior < 1 && (!m.hurt_time || prior)) {
                    const auto after = std::max(0.f, before - animal_damage(e, 1.f - prior));
                    const bool drop = !after && m.player_credit && ctx.game_rule("doMobLoot");
                    if (!drop || (ctx.final_ids() && ctx.can_spawn_linked(1))) {
                        m.health = after;
                        if (!after) {
                            m.activity = {.arrow_fire = m.activity.arrow_fire};
                            m.player_credit = 0;
                        }
                        m.activity.last_hit = 1;
                        if (!prior) m.hurt_time = 10;
                        const auto source = it->id == 19 ? contracts::animal_arrow_event::wither : 0U;
                        arrow_sound_origin(ctx, e, e.position, !after, prior != 0, source | resistance_flag(e));
                        ctx.record(TraceKind::animal_magic_hurt, contracts::block_of(e.position), e.id.value,
                                   contracts::encode_animal_health(after), contracts::encode_animal_health(before));
                        if (drop) award_experience(ctx, e.position, 3);
                    }
                }
            }
        }
        if (effects::tick(*it).ended) it = active.erase(it);
        else ++it;
    }
    if (!e.set_splash_effects(std::move(active))) throw std::logic_error("invalid endermite effect tick");
}

// Record the hit at the victim's feet before movement. The first pulse
// is guarded by the arrow wound. A later pulse consumes one tick of its
// own protection before the end of this entity turn.
void advance_arrow_fire(RuleContext& ctx, Entity& e) {
    auto& m = e.endermite();
    auto& fire = m.activity.arrow_fire;
    if (!fire) return;
    if (water_at(ctx, entity_box(e)).inside) {
        fire = 0;
        return;
    }
    const bool pulse = fire % 20 == 0;
    --fire;
    if (!pulse || !m.health || m.hurt_time ||
        std::ranges::find(e.animal_effects(), effects::id("fire_resistance").value(), &effects::Effect::id) !=
            e.animal_effects().end()) return;
    const auto before = m.health;
    const auto after = std::max(0.f, before - animal_damage(e, 1.f));
    const bool drops = !after && m.player_credit && ctx.game_rule("doMobLoot");
    if (drops && (!ctx.final_ids() || !ctx.can_spawn_linked(1))) return;
    m.health = after;
    m.hurt_time = 10;
    if (!after) {
        m.activity = {.arrow_fire = fire};
        m.player_credit = 0;
    }
    m.activity.last_hit = 1;
    arrow_sound_origin(ctx, e, e.position, !after, false, resistance_flag(e));
    ctx.record(TraceKind::animal_arrow_burn, contracts::block_of(e.position), e.id.value,
               contracts::encode_animal_health(after), contracts::encode_animal_health(before));
    if (drops) award_experience(ctx, e.position, 3);
}

// Movement clears fall distance on contact. Keep the opening distance
// until relocation has determined the final feet and any XP destination.
void land_endermite(RuleContext& ctx, EntityId id, double distance) {
    auto& body = *ctx.entity(id);
    auto& m = body.endermite();
    if (!m.health || m.hurt_time || water_at(ctx, entity_box(body)).inside) return;
    const bool last = ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    const auto safe = AnimalMotionEffects::read(body.animal_effects()).safe_fall_distance();
    const auto points = fall_points(static_cast<float>(distance), safe, last);
    if (points <= 0) return;
    const auto before = m.health;
    const auto after = std::max(0.f, before - animal_damage(body, static_cast<float>(points)));
    const bool reward = !after && m.player_credit && ctx.game_rule("doMobLoot");
    if (reward && (!ctx.final_ids() || !ctx.can_spawn_linked(1)))
        throw std::overflow_error("cannot reserve endermite landing experience");
    m.health = after;
    m.hurt_time = 10;
    if (!after) {
        m.activity = {.arrow_fire = m.activity.arrow_fire};
        m.player_credit = 0;
    }
    m.activity.last_hit = static_cast<float>(std::min(8., points));
    remember_impact(body, static_cast<float>(points));
    ctx.record(TraceKind::animal_fall_hurt, contracts::block_of(body.position), id.value,
               fall_health(body, after), contracts::encode_animal_health(before));
    if (reward) award_experience(ctx, body.position, 3);
}

} // namespace

bool hit_endermite(RuleContext& ctx, const Entity& target, const Entity& projectile,
                   contracts::PlayerKey owner, Vec3 impact, int amount) {
    auto body = target;
    auto& m = body.endermite();
    const bool guarded = m.hurt_time != 0;
    const float prior = guarded ? prior_impact(body) : 0.f;
    // A thrown egg, snowball or pearl makes a zero-point wound. A later
    // arrow can still add damage during those ten protection ticks.
    const auto loss = static_cast<float>(std::min(amount, 8));
    if (guarded && amount <= prior) return false;
    const auto before = m.health;
    m.health = std::max(0.f, before - animal_damage(body, amount - prior));
    const auto v = projectile.velocity;
    if (!guarded) {
        m.hurt_time = 10;
        const auto speed = body.velocity;
        const auto force = damage::knock({speed.x, speed.y, speed.z}, .4f, v.x, v.z, body.on_ground);
        body.velocity = {force.x, force.y, force.z};
    }
    if (projectile.kind == EntityKind::arrow) {
        const auto& arrow = projectile.arrow();
        if (arrow.fire > 0 && m.activity.arrow_fire < 100) m.activity.arrow_fire = 100;
        const auto horizontal = std::hypot(v.x, v.z);
        if (arrow.shot->punch && horizontal >= 1e-4) {
            const auto boost = .6 * arrow.shot->punch / horizontal;
            body.velocity.x += v.x * boost;
            body.velocity.z += v.z * boost;
            body.velocity.y += .1;
        }
    }
    const auto live = ctx.presence_of(owner);
    if (live) m.player_credit = player_credit_ticks;
    const bool rewarded = m.player_credit != 0;
    if (!m.health) {
        m.activity = {.arrow_fire = m.activity.arrow_fire};
        m.player_credit = 0;
    } else if (live && !live->spectator) {
        const auto* player = ctx.peek_player(owner);
        if (player && player->avatar && survival_like(player->avatar->game_mode) &&
            player->avatar->dimension == ctx.dimension() && !player->avatar->living.dead) {
            m.activity.target = owner;
            m.activity.unseen = m.activity.search_delay = m.activity.waypoint = 0;
        }
    }
    m.activity.last_hit = loss;
    remember_impact(body, static_cast<float>(amount));
    if (live) remember_attacker(body, owner, ctx.bundle().protocol == 772);
    if (!valid_velocity(body.velocity) || entity_payload_fault(body)) return false;
    const bool drops = !m.health && rewarded && ctx.game_rule("doMobLoot");
    if (drops && (!ctx.final_ids() || !ctx.can_spawn_linked(1))) return false;
    auto& active = *ctx.entity(body.id);
    active.endermite() = m;
    remember_impact(active, body.animal_effect_profile().high_hit);
    assign_attacker(active, body.animal_attacker());
    active.velocity = body.velocity;
    arrow_sound_origin(ctx, body, body.position, !m.health, guarded, amount > 0 ? resistance_flag(body) : 0U);
    const bool splash = projectile.kind == EntityKind::splash;
    ctx.record(splash ? TraceKind::player_splash_source : TraceKind::player_arrow_source,
               contracts::block_of(impact), owner.hi, owner.lo, projectile.id.value);
    ctx.record(splash ? TraceKind::animal_splash_hurt : TraceKind::endermite_projectile_hurt,
               contracts::block_of(body.position), body.id.value,
               contracts::encode_animal_health(m.health), contracts::encode_animal_health(before));
    if (drops) award_experience(ctx, body.position, 3);
    return true;
}

void run_endermite(RuleContext& ctx, EntityId id, Entity& e) {
    auto& m = e.endermite();
    const auto remove = [&](RemovalReason reason) {
        ctx.record(TraceKind::entity_removed, contracts::block_of(e.position), id.value,
                   static_cast<std::uint64_t>(reason), reason == RemovalReason::hurt ? static_cast<std::uint64_t>(e.kind) : 0);
        ctx.remove_entity(id);
    };
    ++e.tick_count;
    // Natural pearl spawns do not persist past turn 2399, even across a reload.
    if (!ctx.difficulty() || ++m.lifetime == EndermitePayload::expires) {
        remove(RemovalReason::despawned);
        return;
    }
    advance_arrow_fire(ctx, e);
    if (m.hurt_time && !--m.hurt_time) m.activity.last_hit = 0;
    if (m.player_credit) --m.player_credit;
    if (m.health && !e.animal_effects().empty()) advance_magic(ctx, e);
    if (!m.health && ++m.death_time == 20) {
        remove(RemovalReason::hurt);
        return;
    }
    // In the observed free fall the first turn changes the velocity but
    // leaves the feet at the birth position. Landing clips before gravity.
    m.pitch = 0;
    auto p = e.position;
    if (m.health && !sense_endermite(ctx, e)) {
        remove(RemovalReason::despawned);
        return;
    }
    auto v = e.velocity;
    if (std::abs(v.x) < .003) v.x = 0;
    if (std::abs(v.y) < .003) v.y = 0;
    if (std::abs(v.z) < .003) v.z = 0;
    if (m.health && m.activity.target != contracts::PlayerKey{} && !m.activity.unseen)
        pursue_player(ctx, e, v);
    const auto under = contracts::block_of(Vec3{p.x, p.y - .5000001, p.z});
    const auto drag = e.on_ground && ctx.world().contains_y(under.y) ? slipperiness(ctx.block(under)) * .91f : .91f;
    const auto& size = *entity_descriptor(e.kind);
    Vec3 moved{};
    const auto opening = e.on_ground ? 0. : e.fall_distance;
    e.on_ground = detail::move_entity(ctx, p, v, size.width, size.height, &e, &moved);
    if (e.on_ground) e.fall_distance = 0;
    else if (moved.y < 0) {
        // Both releases count each downward step as a float. Only the
        // older one rounds the running sum after every addition.
        e.fall_distance += static_cast<float>(-moved.y);
        if (ctx.bundle().rules->falls != contracts::FallDistance::with_landing)
            e.fall_distance = static_cast<float>(e.fall_distance);
    }
    e.velocity = {v.x * drag, (v.y - .08) * .98f, v.z * drag};
    if (contracts::block_of(p) != contracts::block_of(e.position)) m.activity.waypoint = 0;
    const bool landing = e.on_ground && opening > 0;
    if (p == e.position) {
        if (landing) land_endermite(ctx, id, opening);
        return;
    }
    const auto from = contracts::chunk_of(contracts::block_of(e.position));
    const auto to = contracts::chunk_of(contracts::block_of(p));
    if (from != to) {
        if (!contracts::within_border(p) || !ctx.chunk_generation(to)) {
            e.velocity.x = e.velocity.z = 0;
            p.x = e.position.x;
            p.z = e.position.z;
        } else {
            ctx.record(TraceKind::entity_changed_chunk, contracts::block_of(p), id.value,
                       contracts::pack_chunk(from), contracts::pack_chunk(to));
        }
    }
    const bool last = ctx.bundle().rules->falls == contracts::FallDistance::with_landing;
    const auto distance = opening + (last && moved.y < 0 ? static_cast<float>(-moved.y) : 0.f);
    ctx.relocate_entity(id, p);
    if (landing) land_endermite(ctx, id, distance);
}

} // namespace circuit::gameplay::detail
