// SPDX-License-Identifier: AGPL-3.0-only
#include "hive.hpp"
#include "container_use.hpp"
#include "sensor.hpp"
#include "internal.hpp"
#include "criteria.hpp"
#include "item_wear.hpp"
#include "statistics.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/survival.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace circuit::gameplay::detail {
using contracts::ContainerUse;
using contracts::ContainerUseEvent;
using contracts::ErrorCode;
using contracts::Vec3;

// Keep this launch independent of level, animal and tool draws. The measured
// throws constrain the direction and spread, not the server's random stream.
void drop_from_hand(RuleContext& ctx, Vec3 position, float yaw, float pitch, std::uint64_t seed, ItemStack stack) {
    LevelRandom launch(static_cast<std::int64_t>(seed));
    const double radians = std::numbers::pi / 180;
    const double speed = 0.3 * std::cos(pitch * radians);
    const double angle = 2 * std::numbers::pi * launch.next_double();
    const double spread = 0.02 * launch.next_double();
    Entity drop;
    drop.position = position;
    drop.velocity = {-std::sin(yaw * radians) * speed + std::cos(angle) * spread,
                     0.1 - 0.3 * std::sin(pitch * radians) + 0.2 * (launch.next_double() - 0.5),
                     std::cos(yaw * radians) * speed + std::sin(angle) * spread};
    drop.item().stack = std::move(stack);
    drop.item().pickup_delay = 40;
    drop.item().fire = ctx.bundle().schema.content_release == "1.21.4" ? -1 : 0;
    drop.item().rotation.yaw = launch.next_float() * 360.0f;
    keep_random(drop, launch);
    record_spawn(ctx, ctx.spawn_entity(drop), drop);
}

namespace {
Vec3 center(BlockPos p) { return {p.x + .5, p.y + .5, p.z + .5}; }

bool active(RuleContext& ctx, const PlayerInventory& inventory) {
    if (!inventory.avatar) return false;
    const auto& a = *inventory.avatar;
    const auto presence = ctx.presence_of(inventory.player);
    return presence && !presence->spectator && !a.living.dead && a.living.health > 0 && !a.awaiting_credits &&
           !a.sleeping_at && a.dimension == ctx.dimension() && a.position == presence->position &&
           a.held <= 8 && a.held == presence->held;
}
} // namespace

ContainerPlan plan_collection(RuleContext& ctx, Collection use, BlockPos source, ContainerUse action, ItemStack output) {
    using enum ContainerUse;
    const auto* inv = ctx.peek_player(use.player);
    if (!inv || !active(ctx, *inv)) return std::unexpected(ErrorCode::not_usable);
    const auto& actor = *inv->avatar;
    const bool pour = action == pour_water || action == pour_lava || action == evaporate;
    const auto at = pour ? center(source) : actor.position;
    const auto event = ContainerUseEvent{action, use.slot, at}.payload(source);
    if (!event) return std::unexpected(ErrorCode::out_of_reach);
    const auto selected = static_cast<std::uint8_t>(contracts::hotbar_first + actor.held);
    const Vec3 origin{use.eye.x, use.eye.y - .3f, use.eye.z};
    if (use.survival && inv->slots[use.slot].count > 1 && !player_has_room(*inv, output, selected)) {
        if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::not_usable);
        if (!entity_level(ctx, origin.y)) return std::unexpected(ErrorCode::out_of_bounds);
        if (!ctx.chunk_generation(contracts::chunk_of(contracts::block_of(origin))))
            return std::unexpected(ErrorCode::unloaded_chunk);
    }
    return [&ctx, use, source, action, output, selected, origin, pour, event = *event, yaw = actor.yaw, pitch = actor.pitch] {
        if (action == take_snow) ctx.record(TraceKind::level_event, source, 2001, ctx.block(source).raw());
        ctx.record(TraceKind::container_use, source, use.player.hi, use.player.lo, event);
        if (action == take_water || action == take_lava || action == take_snow) {
            ctx.credit(use.player, {"minecraft:filled_bucket", {}, source, output});
            (void)take_fluid(ctx, source);
        }
        if (action == pour_water || action == pour_lava) (void)pour_fluid(ctx, source, action == pour_lava);
        if (action != evaporate)
            vibration::block(ctx, pour ? vibration::Event::fluid_place : vibration::Event::fluid_pickup, source, use.player);
        auto& inventory = ctx.player(use.player);
        // The statistics probe counts the empty bucket used to draw water.
        if (use.survival && action == take_water)
            statistics::item(ctx, inventory, statistics::used, items::bucket);
        // A hive consumes a glass bottle even in creative. Other creative
        // collections only supply a missing result. Pouring keeps the bucket.
        if (use.survival || action == bottle_honey) {
            auto rest = exchange_container(ctx, inventory, use.slot, selected, output);
            if (!rest.empty() && use.survival) {
                const auto seed = Rng::derive_seed({ctx.now(), use.admission, use.player.hi, use.player.lo, event});
                drop_from_hand(ctx, origin, yaw, pitch, seed, std::move(rest));
            }
        } else if (!pour) {
            const auto same = [&](const auto& s) { return !s.empty() && s.same_kind(output); };
            if (std::ranges::none_of(std::span(inventory.slots).subspan(9), same))
                (void)add_to_player(ctx, inventory, output, selected);
        }
        if (action == bottle_honey) {
            harvest_hive(ctx, source, false);
            if (ctx.bundle().rules->id == contracts::portal_rules) {
                ctx.record(TraceKind::hive_bottle, source, use.player.hi, use.player.lo);
                hives::harvest(ctx, source, use.player);
            }
        }
    };
}

ContainerPlan plan_shear_hive(RuleContext& ctx, const contracts::PlayerUse& use, const PlayerInventory& inventory) {
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    if (!active(ctx, inventory)) return std::unexpected(ErrorCode::not_usable);
    const auto& hand = inventory.slots[use.slot];
    const auto limit = item_wear::limit(hand);
    const bool wear = limit && use.survival && !use.spared &&
                      (!use.wear_stream || !spares_durability(hand, ctx.data(), *use.wear_stream));
    const bool broken = wear && hand.damage >= limit - 1;
    const auto event = ContainerUseEvent{ContainerUse::shear_hive, use.slot, inventory.avatar->position, broken}.payload(use.pos);
    if (!event) return std::unexpected(ErrorCode::out_of_reach);
    const bool combs = ctx.game_rule("doTileDrops");
    if (combs && (!ctx.final_ids() || !ctx.can_spawn_linked(1))) return std::unexpected(ErrorCode::not_usable);
    return [&ctx, use, event = *event, combs, wear] {
        ctx.record(TraceKind::container_use, use.pos, use.player.hi, use.player.lo, event);
        harvest_hive(ctx, use.pos, combs);
        if (ctx.bundle().rules->id == contracts::portal_rules) {
            ctx.record(TraceKind::hive_shear, use.pos, use.player.hi, use.player.lo);
            hives::harvest(ctx, use.pos, use.player);
        }
        if (!wear) return;
        auto& inv = ctx.player(use.player);
        criteria::wear_slot(ctx, inv, use.slot);
    };
}

ContainerPlan plan_powder_snow(RuleContext& ctx, const contracts::PlayerUse& use, BlockState clicked) {
    const auto* inv = ctx.peek_player(use.player);
    if (!inv || !active(ctx, *inv)) return std::unexpected(ErrorCode::not_usable);
    // Non-sneaking cauldron use has already had its turn. A submerged
    // rim refuses the bucket on every face, including an empty side.
    if (!use.sneaking && is_cauldron(clicked)) return std::unexpected(ErrorCode::not_usable);
    const auto replace = [](BlockState s) {
        return s.is_air() || s.is(BlockType::water) || is_lava(s) || single_snow_layer(s) || block_replaceable(s);
    };
    const bool here = replace(clicked);
    const auto at = here ? use.pos : use.pos.relative(use.face);
    if (!(use.reach & (here ? 1 : 2))) return std::unexpected(ErrorCode::out_of_reach);
    if (!in_world(ctx.world(), at)) return std::unexpected(ErrorCode::out_of_bounds);
    if (!ctx.chunk_generation(contracts::chunk_of(at))) return std::unexpected(ErrorCode::unloaded_chunk);
    if (!replace(ctx.block(at))) return std::unexpected(ErrorCode::occupied);
    const auto block = registry::find_block(ctx.bundle().schema.content_release, "powder_snow");
    const auto event = ContainerUseEvent{ContainerUse::place_snow, use.slot, center(at)}.payload(at);
    if (!block || !event) return std::unexpected(ErrorCode::not_usable);
    const auto snow = BlockState::registered(registry::block(*block).default_state);
    return [&ctx, use, at, snow, event = *event] {
        ctx.record(TraceKind::container_use, at, use.player.hi, use.player.lo, event);
        set_block(ctx, at, snow);
        vibration::block(ctx, vibration::Event::block_place, at, use.player);
        if (!use.survival) return;
        auto& inv = ctx.player(use.player);
        inv.slots[use.slot] = ItemStack{items::bucket, 1};
        record_slot(ctx, inv, use.slot);
    };
}

} // namespace circuit::gameplay::detail
