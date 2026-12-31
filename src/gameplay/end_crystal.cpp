// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
#include "body_candidates.hpp"
#include "end_arena.hpp"
#include "sensor.hpp"
#include <circuit/contracts/game_mode.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::detail {
namespace {

// Only the first block above the pedestal must be empty. The entity
// exclusion box, in contrast, reaches two blocks above the pedestal.
bool clear_for_crystal(RuleContext& ctx, BlockPos target) {
    if (!in_world(ctx.world(), target) || !ctx.block(target).is_air()) return false;
    const double x = target.x, y = target.y, z = target.z;
    const physics::Aabb space{x, y, z, x + 1, y + 2, z + 1};
    for (const auto& who : ctx.presences())
        if (!who.spectator && space.intersects(player::body(who.position, ctx.player_pose(who.player)))) return false;
    // The centers of wide bodies and the feet of tall bodies may be in
    // adjacent blocks. Check actual hit boxes after the broad query.
    for (const auto id : body_candidates(ctx, {target.x - 4, target.y - 8, target.z - 4},
                                         {target.x + 4, target.y + 1, target.z + 4})) {
        const auto* e = ctx.peek_entity(id);
        if (e && space.intersects(entity_box(*e))) return false;
    }
    return true;
}

} // namespace

contracts::Result<std::function<void()>> plan_end_crystal(RuleContext& ctx, const contracts::PlayerUse& use,
                                                          BlockState pedestal) {
    using contracts::ErrorCode;
    const auto* inventory = ctx.peek_player(use.player);
    const auto who = ctx.presence_of(use.player);
    if (!inventory || !inventory->avatar || !who || who->spectator) return std::unexpected(ErrorCode::not_usable);
    const auto& avatar = *inventory->avatar;
    if (avatar.living.dead || avatar.living.health <= 0 || avatar.awaiting_credits || avatar.sleeping_at ||
        avatar.dimension != ctx.dimension() || avatar.position != who->position || avatar.held != who->held ||
        avatar.held > 8 || (use.slot != contracts::offhand_slot && use.slot != contracts::hotbar_first + avatar.held) ||
        (avatar.game_mode != 1 && !survival_like(avatar.game_mode)))
        return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    const auto key = physics::registry_state_of(pedestal);
    const auto release = ctx.bundle().schema.content_release;
    const auto base = key ? registry::block_of(*key) : std::nullopt;
    if (!base || (base != registry::find_block(release, "bedrock") && base != registry::find_block(release, "obsidian")))
        return std::unexpected(ErrorCode::not_usable);
    const auto above = use.pos.relative(Direction::up);
    if (!clear_for_crystal(ctx, above) || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);

    return [&ctx, use, above, consume = avatar.game_mode != 1] {
        Entity gem(EntityKind::end_crystal);
        gem.position = {above.x + .5, static_cast<double>(above.y), above.z + .5};
        gem.crystal().bottom = false;
        record_spawn(ctx, ctx.spawn_entity(gem), gem);
        vibration::player_event(ctx, vibration::Event::entity_place, gem.position, use.player);
        arena::placed(ctx);
        if (consume) {
            auto& inv = ctx.player(use.player);
            auto& item = inv.slots[use.slot];
            if (--item.count == 0) item = {};
            record_slot(ctx, inv, use.slot);
        }
    };
}

void tick_end_crystal(RuleContext& ctx, EntityId, Entity& crystal) {
    ++crystal.tick_count;
    if (ctx.dimension() == contracts::DimensionId::the_end)
        crystal_fire(ctx, contracts::block_of(crystal.position));
}

} // namespace circuit::gameplay::detail
