// SPDX-License-Identifier: AGPL-3.0-only
// Container openers: the players viewing a chest, counted by each chest half,
// a barrel or an ender chest, as both official servers count them
// (client/openers, client/barrel, client/enderchest; minecraft.wiki "Chest",
// "Trapped Chest", "Barrel", "Ender Chest"):
// - A player opening a chest views each of its halves; closing its window
//   (leaving too), dying or opening another container stops that.
// - Every change of a half's count, and every recheck while it is viewed,
//   queues the half's block event 1 with the count (the lid clients show);
//   an ender chest's count is of the players viewing their ender inventory
//   through it. A barrel queues none: it is open from its first viewer to
//   its last. A shulker box queues one at each change only.
// - The first viewer schedules a recheck 5 ticks later, which keeps the
//   viewers still in the level, and comes again while any remain. A viewer
//   stays one as far as their window reaches (client/openers2: 9 blocks
//   away, the window closing beyond); closing a window, dying and leaving
//   stop viewing in the command phase.
// - A trapped chest gives its count as power on every side and strongly to
//   the block below; a count that changed tells its neighbors and the
//   neighbors of the block below.
#include "internal.hpp"
#include "sensor.hpp"
#include <algorithm>

namespace circuit::gameplay::detail {
namespace {
constexpr std::uint32_t recheck_ticks = 5;
constexpr std::uint8_t lid_event = 1;

bool is_trapped(BlockState s) { return s.is(BlockType::chest) && s.variant() == 1; }

bool chest_first(BlockState s) { return static_cast<blocks::ChestType>(s.level()) != blocks::ChestType::left; }

// The first viewer opens a barrel, the last one gone closes it.
void opened(RuleContext& ctx, BlockPos pos, bool open, contracts::PlayerKey actor = {}) {
    vibration::block(ctx, open ? vibration::Event::container_open : vibration::Event::container_close, pos, actor);
    const auto s = ctx.block(pos);
    // Heard by the player who opens it too; a chest's halves have one sound.
    if (!s.is(BlockType::chest) || chest_first(s))
        play_block_sound(ctx, pos, open ? contracts::SoundEvent::block_opened : contracts::SoundEvent::block_closed, s, free_pitch(ctx, pos, 0.9f, 1.0f));
    if (s.is(BlockType::barrel)) set_block(ctx, pos, s.with_flag(open));
}

// The blocks a viewer of the container at `pos` views: a chest's halves, a
// barrel, an ender chest.
std::vector<BlockPos> viewed_parts(RuleContext& ctx, BlockPos pos) {
    if (ctx.block(pos).is(BlockType::ender_chest)) return {pos};
    return container_parts(ctx, pos);
}

void count_changed(RuleContext& ctx, BlockPos pos, std::size_t before, std::size_t now) {
    const auto type = ctx.block(pos).type();
    if (type != BlockType::chest && type != BlockType::ender_chest && type != BlockType::shulker_box) return;
    queue_block_event(ctx, {pos, type, lid_event, static_cast<std::uint8_t>(std::min<std::size_t>(now, 255))});
    if (before == now || !is_trapped(ctx.block(pos))) return;
    notify_neighbors(ctx, pos);
    notify_neighbors(ctx, pos.relative(Direction::down), std::nullopt, ctx.block(pos));
}

// A half can miss the close while its column is unloaded. Being in the
// level alone does not make the player a viewer when it loads again, but
// before v15 it was enough.
bool still_viewing(RuleContext& ctx, BlockPos pos, contracts::PlayerKey player) {
    const auto presence = ctx.presence_of(player);
    if (!presence || presence->spectator) return false;
    if (ctx.bundle().rules->id != contracts::portal_rules) return true;
    const auto* inv = ctx.peek_player(player);
    if (!inv || !inv->viewing) return false;
    if (*inv->viewing == pos) return true;
    const auto partner = chest_partner(ctx.block(pos));
    return partner && *inv->viewing == pos.relative(*partner);
}
} // namespace

bool counts_viewers(BlockState s) {
    return s.is(BlockType::chest) || s.is(BlockType::barrel) || s.is(BlockType::ender_chest) || s.is(BlockType::shulker_box);
}

void start_viewing(RuleContext& ctx, PlayerInventory& inv, BlockPos pos) {
    stop_viewing(ctx, inv);
    if (!counts_viewers(ctx.block(pos))) return;
    inv.viewing = pos;
    for (const auto part : viewed_parts(ctx, pos)) {
        auto* be = ctx.block_entity(part);
        if (!be || std::ranges::find(be->viewers, inv.player) != be->viewers.end()) continue;
        be->viewers.push_back(inv.player);
        const auto now = be->viewers.size();
        if (now == 1) {
            opened(ctx, part, true, inv.player);
            // A shulker box's viewers are not rechecked (client/shulker).
            if (!ctx.block(part).is(BlockType::shulker_box)) schedule(ctx, TickList::block, part, ctx.block(part).type(), recheck_ticks, 0);
        }
        count_changed(ctx, part, now - 1, now);
    }
}

void stop_viewing(RuleContext& ctx, PlayerInventory& inv) {
    if (!inv.viewing) return;
    const auto pos = *inv.viewing;
    inv.viewing.reset();
    auto parts = viewed_parts(ctx, pos);
    // If the clicked half was removed, the surviving half is now a
    // single chest. Its viewer list still identifies the closing player.
    if (parts.empty() && ctx.bundle().rules->id == contracts::portal_rules) {
        for (auto dir : contracts::horizontal_directions) {
            const auto other = pos.relative(dir);
            if (!ctx.block(other).is(BlockType::chest)) continue;
            const auto* be = ctx.peek_block_entity(other);
            if (be && std::ranges::find(be->viewers, inv.player) != be->viewers.end()) parts.push_back(other);
        }
    }
    for (const auto part : parts) {
        auto* be = ctx.block_entity(part);
        if (!be) continue;
        const auto it = std::ranges::find(be->viewers, inv.player);
        if (it == be->viewers.end()) continue;
        be->viewers.erase(it);
        const auto now = be->viewers.size();
        if (now == 0) opened(ctx, part, false, inv.player);
        count_changed(ctx, part, now + 1, now);
    }
}

std::uint8_t viewer_count(RuleContext& ctx, BlockPos pos) {
    const auto* be = ctx.peek_block_entity(pos);
    return be ? static_cast<std::uint8_t>(std::min<std::size_t>(be->viewers.size(), 15)) : 0;
}

std::uint8_t trapped_power(RuleContext& ctx, BlockPos pos, BlockState s) { return is_trapped(s) ? viewer_count(ctx, pos) : 0; }

void tick_viewers(RuleContext& ctx, BlockPos pos) {
    auto* be = ctx.block_entity(pos);
    if (!be) return;
    const auto before = be->viewers.size();
    std::erase_if(be->viewers, [&](contracts::PlayerKey v) { return !still_viewing(ctx, pos, v); });
    const auto now = be->viewers.size();
    if (before > 0 && now == 0) opened(ctx, pos, false);
    count_changed(ctx, pos, before, now);
    if (now > 0) schedule(ctx, TickList::block, pos, ctx.block(pos).type(), recheck_ticks, 0);
}

} // namespace circuit::gameplay::detail
