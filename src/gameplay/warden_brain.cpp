// SPDX-License-Identifier: AGPL-3.0-only
#include "team_rules.hpp"
#include "warden_brain.hpp"
#include "block_ray.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "shrieker.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::wardens {
namespace {
using namespace contracts;
using enum WardenAction;

struct Focus {
    entity::Uuid uuid;
    EntityId id{}; // Empty for a player.
    Vec3 feet{}, eyes{};
    physics::Aabb box;
    [[nodiscard]] PlayerKey player() const { return {uuid.high, uuid.low}; }
};

double horizontal(Vec3 a, Vec3 b) {
    return std::hypot(a.x - b.x, a.z - b.z);
}

std::optional<Focus> player_focus(RuleContext& ctx, const Presence& presence) {
    const auto key = presence.player;
    if (presence.spectator || !player_target(ctx, key)) return {};
    const auto pose = ctx.player_pose(key);
    const auto p = presence.position;
    const Vec3 eyes{p.x, p.y + player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose), p.z};
    return Focus{{key.hi, key.lo}, {}, p, eyes, player::body(p, pose)};
}

std::optional<Focus> creature_focus(const Entity& body) {
    if (body.uuid == entity::Uuid{} || !creature_target(body)) return {};
    const auto p = body.position;
    const auto box = entity_box(body);
    const auto eyes = entity_eye_height(body).value_or(static_cast<float>((box.max_y - box.min_y) * .85));
    return Focus{body.uuid, body.id, p, {p.x, p.y + eyes, p.z}, box};
}

std::optional<Focus> resolve(RuleContext& ctx, const Entity& actor, entity::Uuid uuid) {
    if (const auto p = ctx.presence_of({uuid.high, uuid.low})) {
        if (team_rules::allied(ctx, p->player, actor.uuid)) return {};
        return player_focus(ctx, *p);
    }
    if (team_rules::allied(ctx, actor.uuid, uuid)) return {};
    if (const auto id = nearby_creature(ctx, actor, uuid))
        if (const auto* e = ctx.peek_entity(*id)) return creature_focus(*e);
    return {};
}

void release(GroundMobPayload& m) {
    m.victim = {};
    m.activity.target = {};
    m.activity.unseen = m.activity.search_delay = m.activity.waypoint = 0;
}

void focus(GroundMobPayload& m, const Focus& goal) {
    release(m);
    if (goal.id.value) m.victim = goal.uuid;
    else m.activity.target = goal.player();
}

std::optional<Focus> current(RuleContext& ctx, const Entity& actor) {
    const auto& m = actor.mob();
    const auto target = m.activity.target;
    if (target != PlayerKey{}) {
        const auto presence = ctx.presence_of(target);
        if (presence && !team_rules::allied(ctx, target, actor.uuid)) return player_focus(ctx, *presence);
    } else if (m.victim != entity::Uuid{}) {
        return resolve(ctx, actor, m.victim);
    }
    return {};
}

void begin(WardenState& w, WardenAction action) {
    w.action = action;
    w.action_ticks = WardenState::duration(action);
}

void vocalize(RuleContext& ctx, Entity& actor, WardenSound which) {
    auto random = own_random(actor);
    const auto first = random.next_float();
    sound(ctx, actor, which, 1.f + (first - random.next_float()) * .2f);
    keep_random(actor, random);
}

// A sniff chooses a nearby living creature. Physical contact uses the
// actual collision box instead and has a separate twenty-tick cooldown.
std::optional<Focus> closest(RuleContext& ctx, const Entity& actor, bool sniffing) {
    const auto box = entity_box(actor);
    const auto feet = actor.position;
    double best = 0;
    std::optional<Focus> result;
    const auto select = [&](const std::optional<Focus>& option) {
        if (!option) return;
        const auto& other = *option;
        if (other.id.value ? team_rules::allied(ctx, actor.uuid, other.uuid)
                           : team_rules::allied(ctx, other.player(), actor.uuid)) return;
        const auto radius = horizontal(feet, other.feet);
        const auto height = std::abs(feet.y - other.feet.y);
        if (sniffing ? radius > 6. || height > 20. : !box.intersects(other.box)) return;
        const double distance = radius * radius + height * height;
        if (result && (distance > best || (distance == best && result->uuid < other.uuid))) return;
        result = other;
        best = distance;
    };
    for (const auto& p : ctx.presences()) select(player_focus(ctx, p));
    const auto p = block_of(feet);
    const auto side = sniffing ? 6 : 3;
    const auto high = sniffing ? 20 : 4;
    for (const auto id : ctx.entities_in_cells({p.x - side, p.y - high, p.z - side},
                                              {p.x + side, p.y + high, p.z + side}))
        if (const auto* e = ctx.peek_entity(id); e && id != actor.id) select(creature_focus(*e));
    return result;
}

std::optional<Focus> challenger(RuleContext& ctx, const Entity& actor) {
    std::optional<Focus> result;
    unsigned best = 0;
    for (const auto& suspect : actor.mob().warden.read().suspects) {
        if (suspect.anger < 80 || suspect.anger <= best) continue;
        const auto other = resolve(ctx, actor, suspect.uuid);
        if (!other || horizontal(actor.position, other->feet) > 24. ||
            std::abs(actor.position.y - other->feet.y) > 24.) continue;
        result = other;
        best = suspect.anger;
    }
    return result;
}

void face(GroundMobPayload& m, Vec3 eyes, Vec3 goal) {
    const auto r = horizontal(eyes, goal);
    if (r >= 1.e-4) m.head_yaw = arrow_angle(goal.x - eyes.x, goal.z - eyes.z) - 90.f;
    m.pitch = std::clamp(-arrow_angle(r, goal.y - eyes.y), -90.f, 90.f);
}

bool in_range(const Entity& actor, const Focus& target) {
    return horizontal(actor.position, target.feet) <= 15. &&
           std::abs(actor.position.y - target.feet.y) <= 20.;
}

void fire(RuleContext& ctx, Entity& actor, const Focus& target, bool beam) {
    const auto pos = actor.position;
    const Vec3 mouth{pos.x, pos.y + 1.6f, pos.z};
    const auto aim = target.eyes;
    const auto length = std::hypot(aim.x - mouth.x, aim.y - mouth.y, aim.z - mouth.z);
    const Vec3 unit = length > 1.e-7 ?
        Vec3{(aim.x - mouth.x) / length, (aim.y - mouth.y) / length, (aim.z - mouth.z) / length} : Vec3{};
    if (beam) {
        for (const auto point : {mouth, aim})
            ctx.record(TraceKind::warden_beam, block_of(pos), double_bits(point.x), double_bits(point.y),
                       double_bits(point.z));
        sound(ctx, actor, WardenSound::boom);
    } else {
        ctx.record(TraceKind::warden_attack, block_of(pos), actor.id.value);
        vocalize(ctx, actor, WardenSound::attack);
    }
    // Preserve a stable copy while a lethal hit appends its drops.
    const auto snapshot = actor;
    if (target.id.value) {
        if (const auto* other = ctx.peek_entity(target.id); other && other->uuid == target.uuid)
            strike_creature(ctx, snapshot, *other, unit);
    } else if (beam) {
        blast_player(ctx, snapshot, target.player(), unit);
    } else {
        hostile_swing(ctx, snapshot, target.player(), 30.f);
    }
}
} // namespace

bool turn(RuleContext& ctx, EntityId id, HostileProfile profile, std::optional<Vec3>& prey) {
    auto& actor = *ctx.entity(id);
    auto& m = actor.mob();
    auto& a = m.activity;
    if (m.no_ai) return true;
    auto& w = m.warden.edit();
    const auto pos = actor.position;
    const Vec3 eyes{pos.x, pos.y + profile.eyes, pos.z};
    if ((actor.tick_count + id.value) % 120 == 0) shriek::darkness(ctx, pos, 20.);
    if (a.attack_delay) --a.attack_delay;
    a.search_delay = 0;
    if (actor.tick_count % 20 == 0) {
        w.visible_anger = 0;
        for (auto& suspect : w.suspects) {
            --suspect.anger;
            w.visible_anger = std::max(w.visible_anger, suspect.anger);
        }
        std::erase_if(w.suspects, [](const auto& who) { return !who.anger; });
    }

    listen(ctx, actor);
    const bool ready = !w.sonic_cooldown;
    if (w.sonic_cooldown) --w.sonic_cooldown;
    if (w.vibration_cooldown) --w.vibration_cooldown;
    if (w.projectile_cooldown) --w.projectile_cooldown;
    if (w.touch_cooldown) --w.touch_cooldown;
    if (w.sniff_cooldown) --w.sniff_cooldown;
    if (w.disturbance_ticks && !--w.disturbance_ticks) w.disturbance = {};
    const bool expires = !w.dig_cooldown;
    if (w.dig_cooldown) --w.dig_cooldown;

    if (w.buried()) {
        if (w.action == emerge && w.action_ticks == WardenState::duration(emerge) - 1)
            sound(ctx, actor, WardenSound::emerge);
        if (!--w.action_ticks) {
            if (w.action == dig) return false;
            begin(w, idle);
        }
        return true;
    }

    auto target = current(ctx, actor);
    if (target && (horizontal(pos, target->feet) > 24. || std::abs(pos.y - target->feet.y) > 24. ||
                   !anger(w, target->uuid))) target.reset();
    if (!target) release(m);
    else face(m, eyes, target->eyes);

    if (w.action == sonic) {
        if (target) w.dig_cooldown = 1200;
        if (!--w.action_ticks) {
            begin(w, idle);
            w.sonic_cooldown = 40;
        } else if (w.action_ticks == WardenState::duration(sonic) - 35 && target && in_range(actor, *target)) {
            fire(ctx, actor, *target, true);
        }
        return true;
    }
    if (w.action == roar) {
        if (w.action_ticks == WardenState::duration(roar) - 25) sound(ctx, actor, WardenSound::roar);
        if (!--w.action_ticks) {
            begin(w, idle);
            w.sonic_cooldown = 200;
        }
        return true;
    }
    if (!w.touch_cooldown) {
        if (const auto adjacent = closest(ctx, actor, false)) {
            w.touch_cooldown = 20;
            provoke(actor, adjacent->uuid, 35);
            vocalize(ctx, actor, anger(w, adjacent->uuid) >= 40 ? WardenSound::listen_angry : WardenSound::listen);
        }
    }
    if (!target && w.vibration_cooldown != 39) {
        if (auto next = challenger(ctx, actor)) {
            focus(m, *next);
            provoke(actor, next->uuid, 20);
            begin(w, roar);
            return true;
        }
    }
    if (target) {
        begin(w, idle);
        w.dig_cooldown = 1200;
        const bool close = entity_box(actor).inflate(melee_reach_padding, 0, melee_reach_padding)
                               .intersects(target->box) && !first_block(ctx, eyes, target->eyes, RayPurpose::item);
        if (close) {
            a.search_delay = 1;
            if (!a.attack_delay) {
                a.attack_delay = 19;
                w.sonic_cooldown = 40;
                fire(ctx, actor, *target, false);
            }
        } else if (ready && in_range(actor, *target)) {
            begin(w, sonic);
            ctx.record(TraceKind::warden_status, block_of(pos), id.value, 62);
            sound(ctx, actor, WardenSound::charge);
        } else if (target->id.value) prey = target->feet;
        return true;
    }

    if (expires && !w.dig_cooldown && actor.tick_count >= 3) {
        if (!actor.on_ground) return false;
        begin(w, dig);
        sound(ctx, actor, WardenSound::dig);
    } else if (w.action == sniff) {
        if (w.action_ticks == WardenState::duration(sniff)) sound(ctx, actor, WardenSound::sniff);
        if (!--w.action_ticks) {
            begin(w, idle);
            if (const auto near = closest(ctx, actor, true)) {
                provoke(actor, near->uuid, 35);
                w.disturbance = block_of(near->feet);
                w.disturbance_ticks = 100;
                vocalize(ctx, actor, anger(w, near->uuid) >= 40 ? WardenSound::listen_angry : WardenSound::listen);
            }
        }
    } else if (w.disturbance_ticks) {
        const auto at = w.disturbance;
        prey = Vec3{at.x + .5, static_cast<double>(at.y), at.z + .5};
        if (horizontal(pos, *prey) <= 1.) {
            w.disturbance_ticks = 0;
            w.disturbance = {};
            prey.reset();
        }
    } else if (!w.sniff_cooldown && actor.on_ground) {
        auto random = own_random(actor);
        if (random.next_int(20) == 0) {
            begin(w, sniff);
            w.sniff_cooldown = static_cast<std::uint16_t>(100 + random.next_int(101));
        }
        keep_random(actor, random);
    }
    return true;
}

} // namespace circuit::gameplay::detail::wardens
