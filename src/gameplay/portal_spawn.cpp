// SPDX-License-Identifier: AGPL-3.0-only
#include "portal_spawn.hpp"
#include "entity_travel.hpp"
#include "internal.hpp"
#include "nether_travel.hpp"
#include "zombie.hpp"

namespace circuit::gameplay::detail {

// Both official servers, from 980 portal blocks over 1200 ticks at one random
// tick per block and tick: 1 in 2000 on easy, 2 on normal and 3 on hard, none
// on peaceful or without doMobSpawning. Each stood in the middle of the
// lowest block of its portal column, on obsidian, with a full cooldown.
void portal_random_tick(RuleContext& ctx, contracts::BlockPos at) {
    constexpr int odds = 2000;
    if (ctx.bundle().rules->id != contracts::portal_rules || ctx.dimension() != contracts::DimensionId::overworld ||
        !ctx.difficulty() || !ctx.game_rule("doMobSpawning")) return;
    if (ctx.random_int(odds) >= static_cast<int>(ctx.difficulty())) return;
    auto feet = at;
    while (ctx.world().contains_y(feet.y) && is_nether_portal(ctx.block(feet))) --feet.y;
    if (!ctx.world().contains_y(feet.y) || !face_sturdy(ctx, ctx.block(feet), contracts::Direction::up) ||
        !ctx.final_ids() || !ctx.can_spawn_linked(1)) return;
    Entity piglin{EntityKind::zombified_piglin};
    piglin.position = {feet.x + .5, feet.y + 1., feet.z + .5};
    const auto yaw = 360.f * ctx.random_float();
    prepare_undead(ctx, piglin);
    piglin.undead().yaw = piglin.undead().head_yaw = yaw;
    travel::start_cooldown(piglin);
    const auto id = ctx.spawn_entity(piglin);
    record_spawn(ctx, id, *ctx.peek_entity(id));
}

} // namespace circuit::gameplay::detail
