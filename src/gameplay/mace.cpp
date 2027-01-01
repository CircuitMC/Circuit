// SPDX-License-Identifier: AGPL-3.0-only
#include "mace.hpp"
#include "internal.hpp"
#include "team_rules.hpp"
#include "wind_charge.hpp"
#include "zombie_combat.hpp"
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/ground_mob.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::mace {
namespace {
using namespace contracts;

bool companion(const Entity& e, PlayerKey owner) {
    using namespace contracts::wildlife;
    if (e.kind == EntityKind::cat) return e.mob().cat().profile.owner == owner;
    if (e.kind == EntityKind::wolf) return as<Wolf>(e.mob().equipped().profile).owner == owner;
    if (e.kind == EntityKind::parrot) return as<Parrot>(e.mob().equipped().profile).owner == owner;
    return false;
}

double resistance(const Entity& body) {
    if (body.undead_family()) return zombie_combat(body).knockback_resistance;
    if (!body.has_ground_body()) return push_resistance(body);
    const double own = ground_mob_profile(body.kind)->knockback_resistance;
    double scale = own;
    if (equipped_kind(body.kind)) {
        const auto& gear = body.mob().equipped().profile.gear;
        for (unsigned i = 2; i < 6; ++i) {
            const auto* piece = equipment::wearable(gear[i].item);
            if (piece && piece->wears && piece->slot == static_cast<equipment::Slot>(i))
                scale += piece->knockback_resistance;
        }
    }
    return std::min(1., body.attribute(contracts::AttributeKey::knockback_resistance, own,
                                       {{scale - own, contracts::AttributeOperation::add_value}}));
}

void shockwave(RuleContext& ctx, PlayerKey actor, Target victim, bool heavy) {
    const auto at = victim.position;
    const physics::Aabb area{at.x - radius, at.y - radius, at.z - radius,
                             at.x + radius, at.y + radius, at.z + radius};
    for (auto id : entities_intersecting(ctx, area)) {
        if (victim.mob == id) continue;
        const auto* body = ctx.peek_entity(id);
        if (!body || body->kind == EntityKind::armor_stand || !animal::melee_candidate(*body, ctx.bundle(), ctx.dimension()) ||
            team_rules::allied(ctx, actor, body->uuid) || companion(*body, actor)) continue;
        if (const auto change = impulse(at, body->position, resistance(*body), heavy)) {
            const auto v = body->velocity;
            const Vec3 next{v.x + change->x, v.y + change->y, v.z + change->z};
            if (valid_velocity(next)) ctx.entity(id)->velocity = next;
        }
    }
    for (const auto& p : ctx.presences()) {
        if (p.spectator || p.player == actor || p.player == victim.player || !area.intersects(player::body(p.position, ctx.player_pose(p.player))) ||
            team_rules::allied(ctx, actor, p.player)) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || inv->avatar->living.dead) continue;
        const auto attrs = player::attributes(*inv, ctx.data());
        const auto scale = attributes::value(attrs[static_cast<unsigned>(attributes::Attribute::knockback_resistance)]);
        if (const auto v = impulse(at, p.position, scale, heavy)) {
            const auto cell = block_of(p.position);
            ctx.record(TraceKind::mace_bystander, cell, p.player.hi, p.player.lo);
            ctx.record(TraceKind::player_impulse, cell, double_bits(v->x), double_bits(v->y - .0784), double_bits(v->z));
        }
    }
}
} // namespace

void land(RuleContext& ctx, PlayerInventory& from, Target target, float fall, float wind_radius, float wind_strength) {
    const auto origin = from.avatar->position;
    const auto owner = from.player;
    if (fall > 0) {
        from.avatar->fall_distance = 0;
        auto block = target.position;
        block.y -= 1.e-5;
        const bool heavy = fall > 5.f;
        ctx.record(TraceKind::mace_slam, block_of(block), owner.hi, owner.lo, target.grounded ? (heavy ? 2 : 1) : 0);
        shockwave(ctx, owner, target, heavy);
    }
    if (wind_radius > 0 && wind_strength > 0)
        enchanted_wind(ctx, owner, origin, wind_radius, wind_strength);
}
} // namespace circuit::gameplay::detail::mace
