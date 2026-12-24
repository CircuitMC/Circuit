// SPDX-License-Identifier: AGPL-3.0-only
#include "gifts.hpp"
#include "statistics.hpp"
#include "jukebox_use.hpp"
#include "sensor.hpp"
#include "cake.hpp"
#include "internal.hpp"
#include <circuit/gameplay/game_data.hpp>

namespace circuit::gameplay::detail::music {
using contracts::ErrorCode;
namespace {
std::optional<GameData::JukeboxSong> song(RuleContext& ctx, const ItemStack& item) {
    if (item.empty() || !ctx.data() || !ctx.data()->jukebox_song) return {};
    const auto found = ctx.data()->jukebox_song(item);
    if (found && found->valid()) return found;
    return {};
}

BlockState record_state(BlockState block, bool full) {
    const auto id = registry::block_of(block.registry_state()).value();
    const std::array properties{registry::Property{"has_record", full ? "true" : "false"}};
    return BlockState::registered(registry::state_of(id, properties).value());
}

void eject(RuleContext& ctx, BlockPos pos, const ItemStack& item) {
    const auto scatter = [&] { return static_cast<double>((ctx.random_float() - .5f) * .7f); };
    const Vec3 at{pos.x + .5 + scatter(), pos.y + 1.01 + scatter(), pos.z + .5 + scatter()};
    const Vec3 velocity{ctx.random_double() * .2 - .1, .2, ctx.random_double() * .2 - .1};
    spawn_dropped(ctx, contracts::block_of(at), at, velocity, item, 10);
}

void stop(RuleContext& ctx, BlockPos pos, BlockEntity& be) {
    if (!be.playing()) return;
    be.jukebox_ticks = -1;
    gifts::listen(ctx, pos, true, true);
    ctx.record(TraceKind::jukebox_playback, pos, 1011);
}
} // namespace

bool accepts(RuleContext& ctx, const ItemStack& item) {
    return song(ctx, item).has_value();
}

std::uint8_t signal(RuleContext& ctx, BlockPos pos) {
    const auto* be = ctx.peek_block_entity(pos);
    if (be && be->jukebox_ticks)
        if (const auto disc = song(ctx, be->slots.front())) return disc->signal;
    return 0;
}

void create(RuleContext& ctx, BlockPos pos) {
    ctx.create_block_entity(pos, BlockType::other);
    auto& be = *ctx.block_entity(pos);
    be.slots.resize(1);
    be.jukebox_ticks = -1;
}

// Called after a single slot transfer. The ordinary container callback
// notifies comparators, including ones behind a conducting block.
void changed(RuleContext& ctx, BlockPos pos) {
    auto& be = *ctx.block_entity(pos);
    const auto& stack = be.slots.front();
    const bool playing = be.playing();
    if (const auto entry = song(ctx, stack)) {
        be.jukebox_ticks = 0;
        ctx.record(TraceKind::jukebox_playback, pos, 1010, entry->index);
    } else stop(ctx, pos, be);
    // An operator can replace a record with an ordinary item or vice
    // versa. Playback changes even if the occupancy bit stays set.
    const bool toggled = playing != be.playing();
    if (set_block(ctx, pos, record_state(ctx.block(pos), !stack.empty())))
        vibration::block(ctx, vibration::Event::block_change, pos);
    else if (toggled) notify_neighbors(ctx, pos);
}

// Replacement by a command clears inventory. Breaking the block or
// using it by hand releases the actual stack, including its components.
void clear(RuleContext& ctx, BlockPos pos, bool drop) {
    auto* be = ctx.block_entity(pos);
    if (!be || !be->jukebox_ticks || be->slots.front().empty()) return;
    const auto disc = be->slots.front();
    if (drop || ctx.bundle().protocol == 769) stop(ctx, pos, *be);
    else be->jukebox_ticks = -1;
    be->slots.front() = {};
    ctx.record(TraceKind::inventory_changed, pos, 0, contracts::pack_stack(disc), 0);
    if (drop) eject(ctx, pos, disc);
}

std::optional<Plan> interact(RuleContext& ctx, const contracts::PlayerUse& use,
                             const PlayerInventory& inv, BlockState block) {
    const auto full = jukebox_record(block);
    if (!full) return {};
    if (!cake::active(ctx, use, inv)) return std::unexpected(ErrorCode::not_usable);
    if (!(use.reach & 1)) return std::unexpected(ErrorCode::out_of_reach);
    if (use.sneaking && (!inv.slots[contracts::hotbar_first + inv.avatar->held].empty() ||
                         !inv.slots[contracts::offhand_slot].empty())) return {};
    const auto* be = ctx.peek_block_entity(use.pos);
    if (be && !be->jukebox_ticks) return {}; // retained, opaque block data
    if (*full) {
        // A full block uses the main-hand block interaction. A second
        // off-hand click alone cannot pop the disc.
        if (use.slot == contracts::offhand_slot || !be || be->slots.front().empty()) return {};
        if (!ctx.final_ids() || !ctx.can_spawn_linked(1)) return std::unexpected(ErrorCode::counter_overflow);
        return [&ctx, pos = use.pos, block] {
            clear(ctx, pos, true);
            set_block(ctx, pos, record_state(block, false));
            vibration::block(ctx, vibration::Event::block_change, pos);
            container_changed(ctx, pos);
        };
    }
    const auto& item = inv.slots[use.slot];
    if (use.cooling || !accepts(ctx, item)) return {};
    if (!be && !ctx.available_block_entity_order()) return std::unexpected(ErrorCode::counter_overflow);
    return [&ctx, use, initialize = !be] {
        if (initialize) create(ctx, use.pos);
        auto& inv = ctx.player(use.player);
        auto& held = inv.slots[use.slot];
        auto& disc = ctx.block_entity(use.pos)->slots.front();
        disc = held;
        disc.count = 1;
        ctx.record(TraceKind::inventory_changed, use.pos, 0, 0, contracts::pack_stack(disc));
        changed(ctx, use.pos);
        container_changed(ctx, use.pos);
        statistics::award(ctx, inv, "minecraft:play_record");
        if (use.survival) {
            if (!--held.count) held = {};
            record_slot(ctx, inv, use.slot);
        }
    };
}

void tick(RuleContext& ctx, BlockPos pos) {
    const auto* be = ctx.peek_block_entity(pos);
    if (!be || !be->playing()) return;
    const auto entry = song(ctx, be->slots.front());
    if (!entry) return;
    auto& current = *ctx.block_entity(pos);
    auto& elapsed = *current.jukebox_ticks;
    if (elapsed >= static_cast<std::int64_t>(entry->duration) + 20) {
        stop(ctx, pos, current);
        // Playback power drops immediately. The comparator still reads
        // the inserted disc and the hopper may now take it.
        notify_neighbors(ctx, pos);
        return;
    }
    if (elapsed % 20 == 0) {
        ctx.record(TraceKind::jukebox_note, pos, ctx.random_int(4));
        gifts::listen(ctx, pos, true);
    }
    ++elapsed;
}

} // namespace circuit::gameplay::detail::music
