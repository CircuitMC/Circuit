// SPDX-License-Identifier: AGPL-3.0-only
#include "pale_heart.hpp"
#include "creaking.hpp"
#include "block_ray.hpp"
#include "entity_bearing.hpp"
#include "internal.hpp"
#include "team_rules.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail::creaking {
using namespace contracts;
namespace {
const CreakingData& state(const Entity& e) {
    return std::get<CreakingData>(e.mob().equipped().profile.data);
}
CreakingData& edit(Entity& e) {
    return std::get<CreakingData>(e.mob().edit_equipped().profile.data);
}
void emit(RuleContext& ctx, const Entity& e, TraceKind kind, std::uint64_t detail = 0) {
    ctx.record(kind,block_of(e.position),e.id.value,e.mob().silent,detail);
}
bool looks(RuleContext& ctx, const PlayerInventory& p, Vec3 eye, Vec3 pos, double height) {
    constexpr double rad = std::numbers::pi / 180.;
    const double yaw = p.avatar->yaw * rad, pitch = p.avatar->pitch * rad;
    const auto x = pos.x - eye.x, z = pos.z - eye.z;
    const auto horizontal = (z * std::cos(yaw) - x * std::sin(yaw)) * std::cos(pitch);
    // Check several parts of the body independently. A low wall can hide the feet.
    for (const auto offset : {height, height * .5, 0.}) {
        const Vec3 at{pos.x,pos.y + offset,pos.z};
        const double y = at.y - eye.y;
        if (horizontal - y * std::sin(pitch) <= .5 * std::sqrt(x*x + y*y + z*z)) continue;
        if (!first_block(ctx, eye, at, RayPurpose::item)) return true;
    }
    return false;
}
} // namespace

bool bound(const Entity& e) {
    return e.kind == EntityKind::creaking && state(e).home.has_value();
}
bool still(const Entity& e) {
    return e.kind == EntityKind::creaking && (state(e).frozen || state(e).crumbling);
}
bool recoil(RuleContext& ctx, EntityId id, std::uint64_t blow) {
    auto* actor = ctx.entity(id);
    if (!actor || !bound(*actor) || !actor->mob().health || actor->mob().invulnerable) return false;
    auto& data = edit(*actor);
    if (data.recoil || data.crumbling) return false;
    data.recoil = 8;
    emit(ctx,*actor,TraceKind::creaking_recoil,blow);
    hearts::struck(ctx,*actor);
    return true;
}

bool attend(RuleContext& ctx, Entity& e, HostileProfile profile) {
    auto& data = edit(e);
    if (data.recoil) --data.recoil;
    auto& m = e.mob();
    auto& a = m.activity;
    m.victim = {};
    if (profile.no_ai) {
        a.target = {};
        return true;
    }
    const auto before = data;
    std::optional<Presence> selected;
    double best = profile.follow * profile.follow;
    bool watch{}, wake{};
    // Every eligible observer matters, including a second player behind the quarry.
    for (const auto& p : ctx.presences()) {
        if (p.spectator) continue;
        const auto x = p.position.x - e.position.x, y = p.position.y - e.position.y, z = p.position.z - e.position.z;
        const double distance = x*x + y*y + z*z;
        if (distance >= profile.follow * profile.follow || (!before.active && distance >= 144.)) continue;
        const auto* inv = ctx.peek_player(p.player);
        if (!inv || !inv->avatar || team_rules::allied(ctx,p.player,e.uuid)) continue;
        const auto& player = *inv->avatar;
        if (!survival_like(player.game_mode) || player.dimension != ctx.dimension() || player.awaiting_credits ||
            player.living.dead || player.living.health <= 0 || player.position != p.position) continue;
        const auto pose = ctx.player_pose(p.player);
        const Vec3 eye{p.position.x,p.position.y + player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose),p.position.z};
        // A pumpkin changes the response only after the initial look.
        const bool seen = (!before.active || inv->slots[5].item != items::carved_pumpkin) &&
                          looks(ctx,*inv,eye,e.position,profile.eyes);
        watch |= seen;
        wake |= seen && distance < 144.;
        if (!before.active && !seen) continue;
        if (distance < best || (distance == best && (!selected || p.player < selected->player))) {
            selected = p;
            best = distance;
        }
    }
    data.active = wake || (before.active && selected.has_value());
    data.frozen = watch && data.active;
    if (data.active != before.active) emit(ctx,e,data.active ? TraceKind::creaking_active : TraceKind::creaking_rest);
    if (data.frozen != before.frozen) emit(ctx,e,data.frozen ? TraceKind::creaking_watch : TraceKind::creaking_release);
    const auto next = data.active && selected ? selected->player : PlayerKey{};
    if (a.target != next || data.frozen) a.waypoint = a.unseen = a.search_delay = 0;
    a.target = next;
    if (data.frozen) e.velocity.x = e.velocity.z = 0.;
    if (!data.active || data.frozen || !selected) return true;
    const auto pos = selected->position;
    const Vec3 origin{e.position.x,e.position.y+profile.eyes,e.position.z};
    const auto pose = ctx.player_pose(next);
    const Vec3 eye{pos.x,pos.y + player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose),pos.z};
    m.head_yaw = arrow_angle(pos.x - origin.x,pos.z - origin.z) - 90.f;
    if (!a.attack_delay && entity_box(e).inflate(melee_reach_padding,0,melee_reach_padding)
        .intersects(player::body(pos,pose)) && !first_block(ctx,origin,eye,RayPurpose::item)) {
        a.attack_delay = 20;
        hostile_swing(ctx,e,next,profile.attack);
    }
    return true;
}
} // namespace circuit::gameplay::detail::creaking
