// SPDX-License-Identifier: AGPL-3.0-only
#include "happy_ghast.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "monster_habitat.hpp"
#include "mount.hpp"
#include "precipitation.hpp"
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::happy {
using namespace contracts;
namespace {
double squared(Vec3 a, Vec3 b) {
    const auto square = [](double x) { return x * x; };
    return square(a.x - b.x) + square(a.y - b.y) + square(a.z - b.z);
}

Vec3 center(BlockPos p) { return {p.x + .5, p.y + .5, p.z + .5}; }

bool exposed(RuleContext& ctx, Vec3 p) {
    if (ctx.dimension() != DimensionId::overworld) return false;
    if (p.y >= 188. && p.y <= 196.) return true;
    const auto pos = block_of(p);
    if (!ctx.sky().raining || !ctx.world().contains_y(pos.y)) return false;
    const auto top = climate::surface(ctx, pos);
    return top && pos.y >= *top && climate::form(ctx, pos, pos) != climate::Form::none;
}

bool on_top(RuleContext& ctx, const Entity& e) {
    for (const auto& p : ctx.presences()) {
        if (p.spectator || p.position.y < e.position.y + 4. || p.position.y >= e.position.y + 6. ||
            std::abs(p.position.x - e.position.x) >= 2.5 + .3f ||
            std::abs(p.position.z - e.position.z) >= 2.5 + .3f) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (inv && inv->avatar && !inv->avatar->living.dead && !inv->avatar->vehicle.value &&
            !inv->avatar->awaiting_credits) return true;
    }
    return false;
}

bool companion(const Entity& e) {
    if (e.returns) return false;
    if (animal_species(e.kind)) return e.animal().timers.age >= 0 && !e.animal().injury.dead(e.kind);
    if (!e.uses_mob_payload() || !e.mob().health) return false;
    if (e.kind == EntityKind::cat) return e.mob().cat().profile.age >= 0;
    if (e.kind == EntityKind::villager) return e.resident().age >= 0;
    if (e.kind == EntityKind::iron_golem) return true;
    return (equine(e.kind) || e.kind == EntityKind::camel || e.kind == EntityKind::strider ||
            e.kind == EntityKind::happy_ghast) && !e.mob().equipped().profile.young();
}

std::optional<Vec3> follow(RuleContext& ctx, const Entity& e, const EquipmentState& state) {
    const bool young = state.profile.young();
    const bool bare = state.profile.at(GearSlot::body).empty();
    const auto attracts = [&](const ItemStack& s) {
        return s.item == items::snowball || (!young && bare && mounts::harness(s.item));
    };
    std::optional<Vec3> nearest;
    double best = 256.;
    bool tempted{};
    for (const auto& p : ctx.presences()) {
        if (p.spectator || squared(e.position, p.position) > 256.) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead || inv->avatar->awaiting_credits ||
            inv->avatar->vehicle == e.id) continue;
        const bool lure = attracts(inv->slots[hotbar_first + p.held]) || attracts(inv->slots[offhand_slot]);
        if (!lure && (!young || tempted)) continue;
        const auto distance = squared(e.position, p.position);
        if ((lure && !tempted) || distance < best) {
            best = distance;
            nearest = p.position;
            tempted = lure;
        }
    }
    if (young && !nearest) {
        for (auto id : entities_intersecting(ctx, entity_box(e).inflate(16., 16., 16.))) {
            if (id == e.id) continue;
            const auto* other = ctx.peek_entity(id);
            if (!other || !companion(*other)) continue;
            const auto distance = squared(e.position, other->position);
            if (distance < best) {
                best = distance;
                nearest = other->position;
            }
        }
    }
    if (!nearest) return {};
    const auto d = std::sqrt(best);
    const double gap = young ? 2. : 4.;
    if (d <= gap) return e.position;
    const auto fraction = gap / d;
    return Vec3{nearest->x + (e.position.x - nearest->x) * fraction,
                nearest->y + (e.position.y - nearest->y) * fraction + (young ? 1. : 0.),
                nearest->z + (e.position.z - nearest->z) * fraction};
}

// Test the route with the current body size. Never force in a new column
// merely to choose a direction, or treat an unloaded neighbor as clear.
bool clear(RuleContext& ctx, const Entity& e, Vec3 target) {
    if (std::abs(target.y) > 4096. || !within_border(target)) return false;
    std::span<const std::uint32_t> avoided;
    if (const auto* data = ctx.data(); data && data->block_tag_protocol == ctx.bundle().protocol) {
        const auto tag = data->block_tags.find("minecraft:happy_ghast_avoids");
        if (tag != data->block_tags.end()) avoided = tag->second;
    }
    const auto shape = ground_body(e);
    const auto n = std::clamp(static_cast<int>(std::ceil(std::sqrt(squared(e.position, target)))), 1, 32);
    for (int i = 1; i <= n; ++i) {
        const double t = static_cast<double>(i) / n;
        const Vec3 at{std::lerp(e.position.x, target.x, t), std::lerp(e.position.y, target.y, t),
                      std::lerp(e.position.z, target.z, t)};
        if (!spawning::spawn_space(ctx, physics::box_at(at, shape.width, shape.height), true, avoided)) return false;
    }
    return true;
}

std::optional<Vec3> roam(RuleContext& ctx, Entity& e, const HappyGhastData& h, bool descend) {
    auto random = own_random(e);
    const auto home = center(h.home);
    const auto d = std::sqrt(squared(home, e.position));
    const bool returning = d > h.radius;
    const auto offset = [&] { return random.next_int(17) - 8; };
    std::optional<Vec3> goal;
    for (int i = 0; i < 5; ++i) {
        const auto p = e.position;
        Vec3 target{p.x + offset(), p.y + offset(), p.z + offset()};
        if (returning) {
            const auto t = std::min(1., 10. / d);
            target = {std::lerp(p.x, home.x, t), std::lerp(p.y, home.y, t), std::lerp(p.z, home.z, t)};
        } else if (descend) {
            target.y = p.y - 1. - random.next_int(8);
        }
        if (!returning && squared(home, target) > double(h.radius) * h.radius) continue;
        if (squared(target, p) < 1. || !clear(ctx, e, target)) continue;
        goal = target;
        if (returning || descend) break;
        const auto floor = climate::surface(ctx, block_of(target));
        if (floor && std::abs(target.y - *floor) < 10.) break;
    }
    keep_random(e, random);
    return goal;
}
} // namespace

void advance(RuleContext& ctx, Entity& e) {
    auto& m = e.mob();
    auto& a = m.edit_equipped();
    auto& p = a.profile;
    auto& h = std::get<HappyGhastData>(p.data);
    if (!m.health) return;
    e.fall_distance = 0;
    if (m.health < e.maximum_health() && e.tick_count % 20 == 0 &&
        (e.tick_count % 600 == 0 || exposed(ctx, e.position)))
        m.health = std::min(e.maximum_health(), m.health + 1.f);
    if (p.age == -1) {
        a.flight_goal.reset();
        a.flight_delay = 0;
        ctx.record(TraceKind::ghast_grow, block_of(e.position), e.id.value);
    }
    if (p.age < 0) ++p.age;
    else if (p.age > 0) --p.age;
    if (p.age) p.love = 0;
    else if (p.love) --p.love;
    if (!p.love) p.love_cause = {};
    const bool young = p.young();
    const auto driver = a.riders[0];
    const bool riding = driver != PlayerKey{};
    // Newly loaded actors retain a saved timeout through their first
    // sixty updates, even with AI disabled.
    if (!young && on_top(ctx, e)) h.still = 10;
    else if (h.still && e.tick_count > 60) --h.still;
    a.standing_player = !young && h.still > 0;
    if (riding) {
        if (const auto* inv = ctx.peek_player(driver); inv && inv->avatar) {
            auto delta = std::fmod(inv->avatar->yaw - m.yaw, 360.f);
            if (delta >= 180.f) delta -= 360.f;
            if (delta < -180.f) delta += 360.f;
            m.yaw += delta * .08f;
            m.head_yaw = m.yaw;
            m.pitch = inv->avatar->pitch * .5f;
        }
        e.velocity = {};
        a.descending = false;
    }
    if (m.no_ai) return;
    if (!riding && !e.leash()) {
        const int radius = young || !p.at(GearSlot::body).empty() ? 32 : 64;
        const double reset = double(radius + 16);
        if (h.radius != radius || squared(e.position, center(h.home)) > reset * reset) {
            h.radius = radius;
            h.home = block_of(e.position);
            a.flight_goal.reset();
            a.flight_delay = 0;
        }
    }
    if (a.standing_player) {
        m.yaw = m.head_yaw = std::floor(m.yaw / 90.f + .5f) * 90.f;
        a.flight_goal.reset();
        a.flight_delay = 0;
        e.velocity = {};
    }
}

bool stationary(const Entity& e) {
    const auto& a = e.mob().equipped();
    return a.riders[0] != PlayerKey{} || a.standing_player;
}

void steer(RuleContext& ctx, Entity& e, Vec3& v) {
    auto& m = e.mob();
    auto& a = m.edit_equipped();
    if (a.flight_delay) --a.flight_delay;
    if (!a.flight_delay) {
        const auto& h = std::get<HappyGhastData>(a.profile.data);
        if (a.descending) {
            const auto floor = climate::surface(ctx, block_of(e.position));
            if (floor && e.position.y <= *floor + 4.) a.descending = false;
        }
        const auto target = follow(ctx, e, a);
        if (target && *target == e.position) {
            a.flight_goal.reset();
            a.flight_delay = 3;
        } else {
            if (target && clear(ctx, e, *target)) a.flight_goal = target;
            else if (!a.flight_goal || squared(*a.flight_goal, e.position) < 1. ||
                     !clear(ctx, e, *a.flight_goal))
                a.flight_goal = roam(ctx, e, h, a.descending);
            if (a.flight_goal) {
                const auto q = *a.flight_goal;
                const auto distance = std::sqrt(squared(q, e.position));
                if (distance > 1.e-6) {
                    const auto impulse = (.05f / .6f) / distance;
                    v.x += (q.x - e.position.x) * impulse;
                    v.y += (q.y - e.position.y) * impulse;
                    v.z += (q.z - e.position.z) * impulse;
                }
            }
            auto random = own_random(e);
            a.flight_delay = static_cast<std::uint8_t>(2 + random.next_int(5));
            keep_random(e, random);
        }
    }
    if (v.x != 0. || v.z != 0.) m.yaw = m.head_yaw = arrow_angle(v.x, v.z) - 90.f;
    m.pitch = 0;
}
} // namespace circuit::gameplay::detail::happy
