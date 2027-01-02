// SPDX-License-Identifier: AGPL-3.0-only
#include "universal_anger.hpp"
#include "block_ray.hpp"
#include "creeper_hit.hpp"
#include "internal.hpp"
#include "team_rules.hpp"
#include "zombie_combat.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/contracts/wildlife.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/ground_mob.hpp>

namespace circuit::gameplay::detail {
namespace {
using namespace contracts;
namespace wild = contracts::wildlife;

PlayerKey enemy(const Entity& e) {
    switch (e.kind) {
    case EntityKind::zombified_piglin: return e.piglin().angry_at;
    case EntityKind::enderman: case EntityKind::iron_golem: return e.mob().angry_at;
    case EntityKind::wolf: return wild::as<wild::Wolf>(e.mob().equipped().profile).angry_at;
    case EntityKind::bee: return wild::as<wild::Bee>(e.mob().equipped().profile).angry_at;
    case EntityKind::polar_bear: return wild::as<wild::PolarBear>(e.mob().equipped().profile).angry_at;
    default: return {};
    }
}

bool present(RuleContext& ctx, const Presence& p) {
    const auto* inv = ctx.peek_player(p.player);
    if (p.spectator || !inv || !inv->avatar) return false;
    const auto& a = *inv->avatar;
    return survival_like(a.game_mode) && a.dimension == ctx.dimension() && !a.living.dead && a.living.health > 0 &&
           !a.awaiting_credits;
}

// The nearest player in sight. The recordings had one such player only, so
// neither the order nor the reach is known; the reach is that of a search.
PlayerKey next(RuleContext& ctx, const Entity& e, PlayerKey former) {
    const auto eyes = entity_eye_height(e);
    if (!eyes || !ctx.difficulty()) return {};
    const auto* profile = ground_mob_profile(e.kind);
    const double reach = profile ? profile->follow : 35.;
    const auto from = e.position;
    double best = reach * reach;
    PlayerKey result{};
    for (const auto& p : ctx.presences()) {
        if (p.player == former || !present(ctx, p) || team_rules::allied(ctx, p.player, e.uuid)) continue;
        if (e.kind == EntityKind::wolf && wild::as<wild::Wolf>(e.mob().equipped().profile).owner == p.player) continue;
        const double x = p.position.x - from.x, y = p.position.y - from.y, z = p.position.z - from.z;
        const double square = x * x + y * y + z * z;
        if (square > best || (result != PlayerKey{} && square == best && p.player > result)) continue;
        const auto pose = ctx.player_pose(p.player);
        const Vec3 head{p.position.x, p.position.y + player::tall(pose == 3 ? .4f : pose == 5 ? 1.27f : 1.62f, pose), p.position.z};
        if (first_block(ctx, {from.x, from.y + *eyes, from.z}, head, RayPurpose::item)) continue;
        best = square;
        result = p.player;
    }
    return result;
}
} // namespace

void share_anger(RuleContext& ctx, EntityId id) {
    const auto* seen = ctx.peek_entity(id);
    if (!seen || seen->returns) return;
    const auto former = enemy(*seen);
    if (former == PlayerKey{} || !ctx.game_rule("universalAnger")) return;
    const auto* player = ctx.peek_player(former);
    if (!player || !player->avatar || !player->avatar->living.dead || player->avatar->dimension != ctx.dimension()) return;
    if (seen->kind == EntityKind::zombified_piglin ? seen->zombie().no_ai || seen->zombie().health <= 0
                                                   : seen->mob().no_ai || seen->mob().health <= 0) return;
    // Both servers kept no anger in a bee, with another player at hand.
    const auto target = seen->kind == EntityKind::bee ? PlayerKey{} : next(ctx, *seen, former);
    if (target == PlayerKey{} && seen->kind != EntityKind::bee) return;
    auto& e = *ctx.entity(id);
    if (e.kind == EntityKind::zombified_piglin) return provoke_undead(e, target);
    auto& m = e.mob();
    if (e.kind == EntityKind::enderman || e.kind == EntityKind::iron_golem) return ground_reaction(e, target, false);
    if (e.kind == EntityKind::bee) {
        auto& bee = wild::as<wild::Bee>(m.edit_equipped().profile);
        bee.angry_at = {};
        bee.anger = 0;
        bee.rolling = false;
        m.activity.target = {};
        m.activity.unseen = m.activity.search_delay = m.activity.waypoint = 0;
        return;
    }
    // Between 402 and 780 ticks were left 60 ticks after the death.
    auto random = own_random(e);
    const auto anger = 400 + random.next_int(381);
    keep_random(e, random);
    const auto turn = [&](auto& mind) {
        mind.angry_at = target;
        mind.anger = anger;
    };
    if (e.kind == EntityKind::wolf) turn(wild::as<wild::Wolf>(m.edit_equipped().profile));
    else turn(wild::as<wild::PolarBear>(m.edit_equipped().profile));
    m.victim = {};
    m.activity.target = target;
    m.activity.unseen = m.activity.search_delay = m.activity.waypoint = 0;
}

} // namespace circuit::gameplay::detail
