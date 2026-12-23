// SPDX-License-Identifier: AGPL-3.0-only
#include "nether_mobs.hpp"
#include "internal.hpp"
#include "cow_breeding.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/item_ids.hpp>
#include <algorithm>
#include <cmath>

namespace circuit::gameplay::detail::nether {
using namespace contracts;
namespace {
// Both vanilla packs place just the four gold armor items in piglin_safe_armor.
bool gold(std::uint16_t id) {
    return id == items::golden_helmet || id == items::golden_chestplate ||
           id == items::golden_leggings || id == items::golden_boots;
}

bool repels(BlockState state, bool piglin) {
    if (state.is_air() || state.is_unloaded()) return false;
    const auto id = physics::registry_state_of(state);
    const auto key = id ? registry::block_of(*id) : std::nullopt;
    if (!key) return false;
    const auto name = registry::block(*key).name;
    if (!piglin) return name == "nether_portal" || name == "warped_fungus" ||
                         name == "potted_warped_fungus" || name == "respawn_anchor";
    if (name == "soul_campfire") {
        for (auto [k, v] : registry::properties(*id)) if (k == "lit") return v == "true";
        return false;
    }
    return name == "soul_fire" || name == "soul_lantern" || name == "soul_torch" || name == "soul_wall_torch";
}

void refresh(RuleContext& ctx, Entity& actor, bool piglin) {
    auto& a = actor.mob().edit_equipped();
    if (a.repellent_ticks && --a.repellent_ticks) return;
    a.repellent_ticks = 20;
    a.repellent.reset();
    const auto from = block_of(actor.position);
    int distance = 65;
    for (int y = -4; y <= 4; ++y) {
        if (!ctx.world().contains_y(from.y + y)) continue;
        for (int z = -8; z <= 8; ++z) for (int x = -8; x <= 8; ++x) {
            const int d = x * x + y * y + z * z;
            if (d >= distance) continue;
            const BlockPos pos{from.x + x, from.y + y, from.z + z};
            if (repels(ctx.block(pos), piglin)) {
                distance = d;
                a.repellent = pos;
            }
        }
    }
}
} // namespace

void clear(Entity& e) {
    auto& m = e.mob();
    m.victim = {};
    m.activity.target = {};
    m.activity.waypoint = m.activity.unseen = m.activity.search_delay = 0;
}

void sound(RuleContext& ctx, Entity& e, TraceKind kind) {
    if (e.mob().silent) return;
    auto r = own_random(e);
    const auto first = r.next_float();
    const float pitch = (e.mob().equipped().profile.young() ? 1.5f : 1.f) + (first - r.next_float()) * .2f;
    keep_random(e, r);
    projectile_sound(ctx, kind, e.id, e.position, pitch);
}

void anger(Entity& e, PlayerKey target) {
    auto& m = e.mob();
    if (!pig(e.kind) || !m.health || m.no_ai || target == PlayerKey{} || m.equipped().profile.young()) return;
    m.anger_time = 601;
    m.angry_at = target;
}

void cool(Entity& e) {
    auto& m = e.mob();
    if (m.anger_time && !--m.anger_time) m.angry_at = {};
}

bool hostile(const Entity& actor, const PlayerInventory& player) {
    const auto& m = actor.mob();
    const auto& state = m.equipped();
    if (actor.kind == EntityKind::hoglin) return !state.repellent && !state.profile.love && !state.flee;
    if (actor.kind != EntityKind::piglin) return true;
    if (state.admire || state.profile.young() || state.flee) return false;
    if (m.anger_time) return m.angry_at == player.player;
    for (unsigned i = 5; i <= 8; ++i) if (gold(player.slots[i].item)) return false;
    return true;
}

bool prey(const Entity& e, const Entity& other) {
    if (other.kind == EntityKind::armor_stand || other.kind == EntityKind::creeper) return false;
    const auto& m = e.mob();
    const auto& a = m.equipped();
    if (e.kind == EntityKind::zoglin) {
        if (other.kind == EntityKind::zoglin) return false;
        return !other.fish_family() && animal::accepts_arrow(other);
    }
    if (a.flee || a.admire || (pig(e.kind) && a.profile.young())) return false;
    if (m.victim == other.uuid && other.uses_mob_payload()) return other.mob().health > 0;
    if (!pig(e.kind)) return false;
    if (other.kind == EntityKind::wither_skeleton) return other.undead().health > 0;
    if (other.kind != EntityKind::hoglin || e.kind == EntityKind::piglin_brute || a.hunting_delay ||
        std::get<NetherData>(a.profile.data).cannot_hunt || !other.mob().health) return false;
    const auto& target = other.mob().equipped().profile;
    return !target.young() && !std::get<NetherData>(target.data).cannot_hunt;
}

void hunt(Entity& e, const Entity& other) {
    if (!pig(e.kind) || other.uuid == entity::Uuid{}) return;
    anger(e, {other.uuid.high, other.uuid.low});
    if (e.kind == EntityKind::piglin && other.kind == EntityKind::hoglin) {
        auto r = own_random(e);
        e.mob().edit_equipped().hunting_delay = static_cast<std::uint16_t>(601 + r.next_int(1801));
        keep_random(e, r);
    }
}

std::optional<Vec3> avoid(RuleContext& ctx, Entity& e) {
    const bool piglin = e.kind == EntityKind::piglin;
    if (!piglin && e.kind != EntityKind::hoglin) return {};
    refresh(ctx, e, piglin);
    auto& a = e.mob().edit_equipped();
    const auto here = e.position;
    double limit = 9.;
    std::optional<Vec3> threat;
    if (a.repellent) {
        const auto p = *a.repellent;
        const double d = std::hypot(p.x + .5 - here.x, p.y + .5 - here.y, p.z + .5 - here.z);
        if (d < 8.) {
            threat = Vec3{p.x + .5, p.y + .5, p.z + .5};
            limit = d;
        } else a.repellent.reset();
    }
    if (piglin || a.flee) {
        for (auto id : entities_intersecting(ctx, entity_box(e).inflate(8., 4., 8.))) {
            const auto* other = ctx.peek_entity(id);
            if (!other || id == e.id) continue;
            const bool enemy = piglin ? other->kind == EntityKind::zombified_piglin || other->kind == EntityKind::zoglin ||
                (a.profile.young() && (other->kind == EntityKind::wither_skeleton || other->kind == EntityKind::hoglin))
                : pig(other->kind);
            if (!enemy) continue;
            const auto pos = other->position;
            const double d = std::hypot(pos.x - here.x, pos.y - here.y, pos.z - here.z);
            if (d < limit) { limit = d; threat = pos; }
        }
    }
    if (a.flee && !threat) {
        if (const auto player = ctx.nearest_player(here, 16.)) threat = player->position;
    }
    if (!threat) return {};
    clear(e);
    const auto dx = here.x - threat->x, dz = here.z - threat->z;
    const auto d = std::hypot(dx, dz);
    if (d < .001) return Vec3{here.x + 8., here.y, here.z};
    return Vec3{here.x + 8. * dx / d, here.y, here.z + 8. * dz / d};
}
} // namespace circuit::gameplay::detail::nether
