// SPDX-License-Identifier: AGPL-3.0-only
#include "arrow_target.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "player_internal.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/avatars.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/living.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {
namespace {
using contracts::PlayerKey;
using contracts::Vec3;
using attributes::Attribute;

bool targetable(const RuleContext& ctx, const PlayerAvatar& a, const Presence& player) {
    return !player.spectator && a.game_mode != 3 && a.dimension == ctx.dimension() &&
           !a.living.dead && a.living.health > 0 && !a.awaiting_credits && a.position == player.position;
}

// Shield activation is input for this tick. A change to the hand, the
// selected slot or the body can make an earlier report stale.
std::optional<std::uint8_t> shield_at(RuleContext& ctx, const PlayerInventory& inventory, Vec3 from) {
    const auto slot = ctx.raised_shield(inventory.player);
    const auto& a = *inventory.avatar;
    if (!slot || a.sleeping_at || (*slot != contracts::offhand_slot && *slot != contracts::hotbar_first + a.held))
        return {};
    if (*slot >= inventory.slots.size()) return {};
    const auto& shield = inventory.slots[*slot];
    if (shield.empty() || shield.item != items::shield) return {};
    const auto yaw = a.yaw * std::numbers::pi / 180;
    const double forward = (from.z - a.position.z) * std::cos(yaw) - (from.x - a.position.x) * std::sin(yaw);
    return forward > 0 ? slot : std::nullopt;
}

// The first velocity sent for a stationary target includes one movement
// step. The push from Punch adds to the ordinary hit before that step.
std::optional<Vec3> impact_velocity(const PlayerAvatar& a, Vec3 incident, bool fresh, std::uint8_t punch, double resistance) {
    const double horizontal = std::hypot(incident.x, incident.z);
    const double scale = std::max(0.0, 1.0 - resistance);
    if ((!fresh && !punch) || scale == 0.0 || horizontal < 1e-4) return {};
    damage::Velocity v{0, -0.0784, 0};
    if (fresh) v = damage::knock(v, 0.4f * scale, incident.x, incident.z, a.on_ground);
    if (punch) {
        const auto push = 0.6 * punch * scale / horizontal;
        v.x += incident.x * push;
        v.z += incident.z * push;
        v.y += 0.1;
    }
    const double drag = a.on_ground ? 0.6f * 0.91f : 0.91f;
    return Vec3{v.x * drag, (v.y - 0.08) * 0.98f, v.z * drag};
}

void report(RuleContext& ctx, const Entity& arrow, const PlayerInventory& victim, Vec3 at,
            std::uint64_t flags, std::optional<Vec3> push) {
    const auto& a = *victim.avatar;
    const auto& shot = *arrow.arrow().shot;
    const auto cell = contracts::block_of(a.position);
    const auto angle = arrow_angle(-arrow.velocity.x, -arrow.velocity.z) - a.yaw;
    flags |= static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(angle)) << 32;
    if (push) flags |= contracts::hurt_event::impulse;
    ctx.record(TraceKind::player_arrow_source, contracts::block_of(at), shot.owner.hi, shot.owner.lo, arrow.id.value);
    ctx.record(TraceKind::player_hurt, cell, victim.player.hi, victim.player.lo, flags | static_cast<std::uint64_t>(Harm::arrow));
    if (push) ctx.record(TraceKind::player_impulse, cell, contracts::double_bits(push->x),
                         contracts::double_bits(push->y), contracts::double_bits(push->z));
}
} // namespace

std::optional<ArrowPlayerHit> first_arrow_player(RuleContext& ctx, const Entity& arrow, double limit) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return {};
    std::optional<PlayerKey> excluded;
    const auto owner = [&](const auto& shot) {
        if (!shot) return false;
        if (!shot->left_owner) excluded = shot->owner;
        return true;
    };
    if (arrow.kind == EntityKind::snowball) {
        if (!owner(arrow.snowball().thrown)) return {};
    } else if (arrow.kind == EntityKind::egg) {
        if (!owner(arrow.egg().thrown)) return {};
    } else if (arrow.kind == EntityKind::experience_bottle) {
        if (!owner(arrow.experience_bottle().thrown)) return {};
    } else if (arrow.kind == EntityKind::ender_pearl) {
        if (!owner(arrow.ender_pearl().thrown)) return {};
    } else if (arrow.kind != EntityKind::arrow || !owner(arrow.arrow().shot)) return {};
    std::optional<ArrowPlayerHit> closest;
    const auto margin = arrow_margin(ctx, arrow);
    for (const auto& p : ctx.presences()) {
        if (p.spectator || excluded == p.player) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || !targetable(ctx, *inv->avatar, p)) continue;
        const auto pose = ctx.player_pose(p.player);
        const auto width = inv->avatar->sleeping_at ? 0.2f : 0.6f;
        const auto height = inv->avatar->sleeping_at ? 0.2f : pose == 3 ? 0.6f : pose == 5 ? 1.5f : 1.8f;
        const auto fraction = arrow_intersection(arrow, physics::box_at(p.position, width, height), margin);
        if (fraction && *fraction < limit) {
            limit = *fraction;
            closest = ArrowPlayerHit{p.player, limit};
        }
    }
    return closest;
}

bool hit_arrow_player(RuleContext& ctx, const Entity& arrow, PlayerKey victim, Vec3 impact, int damage) {
    const auto& shot = arrow.arrow().shot;
    if (!shot || damage <= 0 || ctx.bundle().rules->id != contracts::portal_rules ||
        (!shot->left_owner && shot->owner == victim)) return false;
    const auto presence = ctx.presence_of(victim);
    const auto* current = ctx.peek_player(victim);
    if (!presence || !current || !current->avatar || !targetable(ctx, *current->avatar, *presence) ||
        !survival_like(current->avatar->game_mode)) return false;

    auto& inv = ctx.player(victim);
    auto& a = *inv.avatar;
    if (const auto slot = shield_at(ctx, inv, arrow.position)) {
        const auto& components = inv.slots[*slot].components;
        if (damage >= 3 && !std::ranges::any_of(components.added(), [](const auto& c) { return c.type == 4; }))
            player::damage_slot(ctx, inv, *slot, std::min(damage, contracts::max_held_wear - 1) + 1);
        if (a.living.hurt_cooldown <= 10) {
            a.living.hurt_cooldown = 20;
            a.living.last_hurt = 0;
        }
        report(ctx, arrow, inv, impact, contracts::hurt_event::blocked, {});
        return false;
    }
    const auto attributes = player::attributes(inv, ctx.data());
    const auto value = [&](Attribute key) { return attributes::value(attributes[static_cast<unsigned>(key)]); };
    const auto hit = player::hit(ctx, inv, a, Harm::arrow, static_cast<float>(damage), true);
    if (!hit.applied) return false;
    // Deflection and immunity return above. Do not grant a potion to
    // the shooter, a dead victim, or another player in the same cell.
    if (!hit.lethal && !shot->projectile.empty()) {
        const auto* data = ctx.data();
        if (data && data->arrow_effects_of) {
            if (const auto result = data->arrow_effects_of(shot->projectile); result && !result->effects.empty()) {
                for (const auto& [id, level] : result->effects) living::give(a.living, id, level);
                living::finish_tick(a.living);
            }
        }
    }
    if (arrow.arrow().fire > 0 && !hit.lethal) {
        const auto fire = static_cast<std::int32_t>(std::clamp(100 * value(Attribute::burning_time), 0.0, 32767.0));
        a.living.fire_ticks = std::max(a.living.fire_ticks, fire);
    }
    const auto push = impact_velocity(a, arrow.velocity, hit.fresh, shot->punch, value(Attribute::knockback_resistance));
    const auto flags = (hit.fresh ? contracts::hurt_event::fresh : 0) | (hit.lethal ? contracts::hurt_event::killed : 0);
    report(ctx, arrow, inv, impact, flags, push);
    if (hit.lethal) {
        player_death(ctx, victim, a);
        ctx.remove_dead_player(victim);
    }
    return true;
}
} // namespace circuit::gameplay::detail
