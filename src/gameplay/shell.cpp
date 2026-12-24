// SPDX-License-Identifier: AGPL-3.0-only
#include "shell.hpp"
#include "focus.hpp"
#include "guided.hpp"
#include "internal.hpp"
#include "monster_habitat.hpp"
#include "sensor.hpp"
#include <circuit/gameplay/ground_mob.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::shell {
using namespace contracts;

namespace {
Vec3 snap(BlockPos p) { return {p.x + .5, double(p.y), p.z + .5}; }

physics::Aabb extended(Vec3 at, Direction support, float amount) {
    auto box = physics::box_at(at, 1., 1.);
    const auto d = offset(opposite(support));
    const auto lift = .5 - .5 * std::cos(std::numbers::pi * amount);
    box.min_x += std::min(0, d.dx) * lift;
    box.min_y += std::min(0, d.dy) * lift;
    box.min_z += std::min(0, d.dz) * lift;
    box.max_x += std::max(0, d.dx) * lift;
    box.max_y += std::max(0, d.dy) * lift;
    box.max_z += std::max(0, d.dz) * lift;
    return box;
}

bool loaded(RuleContext& ctx, BlockPos p) {
    return within_border(p) && ctx.world().contains_y(p.y) && ctx.chunk_generation(chunk_of(p));
}

// Nothing is in the way above the highest blocks.
bool vacant(RuleContext& ctx, physics::Aabb box) {
    const double top = ctx.world().min_y + ctx.world().height;
    box.max_y = std::min(box.max_y, top);
    return box.min_y >= top || spawning::spawn_space(ctx, box, false);
}

bool supported(RuleContext& ctx, BlockPos p, Direction face) {
    const auto wall = p.relative(face);
    return loaded(ctx, wall) && face_sturdy(ctx, ctx.block(wall), opposite(face)) &&
           vacant(ctx, extended(snap(p), face, 1.f).deflate(1.e-6));
}

std::optional<Direction> attach(RuleContext& ctx, BlockPos p) {
    for (auto d : all_directions) if (supported(ctx, p, d)) return d;
    return {};
}

void relocate(RuleContext& ctx, Entity& actor, BlockPos p) {
    const auto from = chunk_of(block_of(actor.position)), to = chunk_of(p);
    actor.velocity = {};
    actor.fall_distance = 0;
    if (from != to)
        ctx.record(TraceKind::entity_changed_chunk, p, actor.id.value, pack_chunk(from), pack_chunk(to));
    if (actor.position != snap(p)) ctx.relocate_entity(actor.id, snap(p));
}

void cover(EquipmentProfile& profile, ShulkerData& s, bool closed) {
    auto& attrs = profile.attributes;
    if (std::ranges::find(attrs, GearAttribute::armor) == attrs.end())
        attrs.insert(attrs.begin(), GearAttribute::armor);
    s.covered = closed;
}

bool teleport(RuleContext& ctx, Entity& actor) {
    const auto from = actor.position;
    const auto pos = block_of(from);
    auto random = own_random(actor);
    for (int i = 0; i != 5; ++i) {
        const BlockPos p{pos.x + random.next_int(17) - 8, pos.y + random.next_int(17) - 8,
                         pos.z + random.next_int(17) - 8};
        if (p == pos || !loaded(ctx, p) || p.y <= ctx.world().min_y || !ctx.block(p).is_air()) continue;
        const auto face = attach(ctx, p);
        if (!face) continue;
        const auto space = physics::box_at(snap(p), 1., 1.).deflate(1.e-6);
        const auto nearby = entities_intersecting(ctx, space);
        if (std::ranges::any_of(nearby, [&](EntityId id) {
            const auto* e = ctx.peek_entity(id);
            return e && id != actor.id && (e->leash_body() || e->kind == EntityKind::armor_stand);
        })) continue;
        keep_random(actor, random);
        auto& m = actor.mob();
        auto& gear = m.edit_equipped();
        auto& data = std::get<ShulkerData>(gear.profile.data);
        data.face = std::to_underlying(*face);
        data.peek = 0;
        gear.aim.edit() = {};
        m.victim = {};
        m.activity.target = {};
        m.activity.search_delay = m.activity.unseen = m.activity.waypoint = 0;
        const auto owner = actor.uuid;
        if (!m.silent) ctx.record(TraceKind::shulker_teleport, pos, actor.id.value);
        relocate(ctx, actor, p);
        vibration::offer(ctx, {vibration::Event::teleport, from, owner});
        return true;
    }
    keep_random(actor, random);
    return false;
}

void peek(RuleContext& ctx, Entity& actor, ShulkerData& s, std::uint8_t amount) {
    if (amount == s.peek) return;
    cover(actor.mob().edit_equipped().profile, s, !amount);
    s.peek = amount;
    if (!actor.mob().silent)
        ctx.record(amount ? TraceKind::shulker_open : TraceKind::shulker_close, block_of(actor.position), actor.id.value);
    vibration::offer(ctx, {amount ? vibration::Event::container_open : vibration::Event::container_close,
                           actor.position, actor.uuid});
}
} // namespace

physics::Aabb bounds(const Entity& actor) {
    const auto& a = actor.mob().equipped();
    return extended(actor.position, Direction(std::get<ShulkerData>(a.profile.data).face), a.aim.read().opening);
}

void advance(RuleContext& ctx, EntityId id) {
    auto& actor = *ctx.entity(id);
    const auto p = block_of(actor.position);
    if (!ctx.vehicle_of(id).value) relocate(ctx, actor, p);
    auto& m = actor.mob();
    auto& gear = m.edit_equipped();
    auto& s = std::get<ShulkerData>(gear.profile.data);
    auto& aim = gear.aim.edit();
    bool shoot{};
    float pitch{};
    std::optional<focus::Target> target;
    if (!m.no_ai && m.health > 0) {
        if (!ctx.vehicle_of(id).value && !supported(ctx, p, Direction(s.face))) {
            if (auto face = attach(ctx, p)) s.face = std::to_underlying(*face);
            else if (teleport(ctx, actor)) return;
        }
        auto random = own_random(actor);
        const bool search = m.victim != entity::Uuid{} || m.activity.target != PlayerKey{} || !random.next_int(10);
        if (ctx.difficulty())
            target = focus::select(ctx, actor, aim.target[0], aim.target[0] ? 20. : 16., search);
        auto& timer = aim.delay[0];
        if (target) {
            if (target->identity != aim.target[0]) {
                timer = 20;
                aim.target[0] = target->identity;
            }
            peek(ctx, actor, s, 100);
            focus::look(actor, *target, .5);
            if (!timer || !--timer) {
                shoot = true;
                timer = 20 + random.next_int(10) * 10;
                const auto first = random.next_float();
                pitch = 1.f + (first - random.next_float()) * .2f;
            }
        } else if (aim.target[0]) {
            aim.target[0] = {};
            timer = 0;
            m.victim = {};
            m.activity.target = {};
            peek(ctx, actor, s, 0);
        } else if (timer) {
            if (!--timer) peek(ctx, actor, s, 0);
        } else if (!random.next_int(40) && supported(ctx, p, Direction(s.face))) {
            timer = 20 + random.next_int(3) * 20;
            peek(ctx, actor, s, 30);
        }
        keep_random(actor, random);
    }
    const auto goal = s.peek * .01f;
    if (aim.opening < goal) aim.opening = std::min(goal, aim.opening + .05f);
    else if (aim.opening > goal) aim.opening = std::max(goal, aim.opening - .05f);
    if (!shoot) return;
    const auto box = bounds(actor);
    const Entity source = actor;
    const Vec3 muzzle{source.position.x, source.position.y + (box.max_y - box.min_y) * .5, source.position.z};
    if (guided::shoot(ctx, source, muzzle, target->at(target->height * .5), target->identity.identity) &&
        !source.mob().silent)
        ctx.record(TraceKind::shulker_shoot, p, id.value, std::bit_cast<std::uint32_t>(pitch));
}

// A second shell can only occupy a vacated cell. Do not spend a spawn
// identity or advance a child's stream until the parent has really moved.
void hurt(RuleContext& ctx, EntityId id, bool missile) {
    auto& actor = *ctx.entity(id);
    auto& m = actor.mob();
    if (!m.health || m.no_ai) return;
    if (m.health < 15.f) {
        auto random = own_random(actor);
        const bool flee = random.next_int(4) == 0;
        keep_random(actor, random);
        if (flee) {
            teleport(ctx, actor);
            return;
        }
    }
    const auto s = std::get<ShulkerData>(m.equipped().profile.data);
    if (!missile || !s.peek) return;
    const auto prev = actor.position;
    const auto area = bounds(actor).inflate(8., 8., 8.);
    if (!teleport(ctx, actor) || !ctx.final_ids() || !ctx.can_spawn_linked(1)) return;
    unsigned count{};
    for (const auto other : entities_intersecting(ctx, area)) {
        const auto* e = ctx.peek_entity(other);
        if (e && other != id && e->kind == EntityKind::shulker && e->mob().health > 0) ++count;
    }
    auto& parent = *ctx.entity(id);
    auto random = own_random(parent);
    const bool duplicate = random.next_float() >= count * .2f;
    keep_random(parent, random);
    if (!duplicate) return;
    Entity child{EntityKind::shulker};
    child.position = prev;
    auto& shell = std::get<ShulkerData>(child.mob().edit_equipped().profile.data);
    shell.color = s.color;
    const auto fresh = ctx.spawn_entity(child);
    record_spawn(ctx, fresh, *ctx.peek_entity(fresh));
}
} // namespace circuit::gameplay::detail::shell
