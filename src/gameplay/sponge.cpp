// SPDX-License-Identifier: AGPL-3.0-only
#include "sponge.hpp"
#include "growth.hpp"
#include "internal.hpp"
#include <circuit/gameplay/items.hpp>
#include <array>
#include <bit>
#include <bitset>

namespace circuit::gameplay::detail::sponge {
namespace {
constexpr int reach = 6;
constexpr int side = 2 * reach + 1;
constexpr int capacity = 64;

std::string_view name_of(BlockState s) {
    if (!s.is(BlockType::other)) return {};
    const auto id = registry::block_of(s.registry_state());
    return id ? registry::game_name(*id) : std::string_view{};
}

BlockState block(RuleContext& ctx, std::string_view name) {
    const auto id = registry::find_block(ctx.bundle().schema.content_release, name).value();
    return BlockState::registered(registry::block(id).default_state);
}

bool drain(RuleContext& ctx, BlockPos pos) {
    const auto state = ctx.block(pos);
    if (state.is(BlockType::water)) return set_block(ctx, pos, blocks::air());
    const auto name = name_of(state);
    if (name == "barrier") return false;
    if (name == "bubble_column" || name == "seagrass" || name == "tall_seagrass")
        return set_block(ctx, pos, blocks::air());
    if (name == "kelp" || name == "kelp_plant") {
        if (ctx.game_rule("doTileDrops")) drop_items(ctx, pos, state);
        return set_block(ctx, pos, blocks::air());
    }
    if (!waterlogged(state)) return false;
    const auto dry = with_water(state, false);
    if (!dry || !set_block(ctx, pos, *dry)) return false;
    // A block that could not stand any more breaks once its water is gone
    // (drained_blocks).
    if (growth::live(ctx) && ctx.block(pos) == *dry) {
        // Living coral left dry draws the time of its death even if it breaks at once.
        if (dry->is(BlockType::coral_fan) || dry->is(BlockType::coral_wall_fan)) coral_placed(ctx, pos, *dry);
        const bool stands = dry->is(BlockType::other) ? (!needs_support(*dry) || supported_at(ctx, pos, *dry)) && growth::holds(ctx, pos, *dry) : can_survive(ctx, pos, *dry);
        if (!stands) destroy_block(ctx, pos);
    }
    return true;
}

bool absorb(RuleContext& ctx, BlockPos origin) {
    // Each pass is bounded independently. A first full neighbor update
    // can reach the same dry sponge again before placement finishes.
    std::array<BlockPos, capacity + 1> queue;
    queue[0] = origin;
    int begin = 0;
    int end = 1;
    std::bitset<side * side * side> visited;
    visited.set(visited.size() / 2);
    for (int distance = 1; begin < end && distance <= reach; ++distance) {
        const int limit = end;
        while (begin < limit) {
            const auto current = queue[begin++];
            for (const auto face : contracts::all_directions) {
                const auto p = current.relative(face);
                const int index = ((p.y - origin.y + reach) * side + (p.z - origin.z + reach)) * side +
                                  (p.x - origin.x + reach);
                if (visited.test(index)) continue;
                visited.set(index);
                if (!drain(ctx, p)) continue;
                queue[end++] = p;
                if (end == capacity + 1) return true;
            }
        }
    }
    return end > 1;
}
} // namespace

void update(RuleContext& ctx, BlockPos pos, BlockState state, bool placed) {
    const auto name = name_of(state);
    if (name == "sponge") {
        if (!absorb(ctx, pos)) return;
        set_block(ctx, pos, block(ctx, "wet_sponge"));
        ctx.record(TraceKind::sponge_sound, pos, 0);
    } else if (placed && name == "wet_sponge" && ctx.dimension() == contracts::DimensionId::the_nether) {
        set_block(ctx, pos, block(ctx, "sponge"));
        const auto event = ctx.record(TraceKind::level_event, pos, 2009);
        // A reproducible cosmetic draw. The sound never takes a draw
        // from the level stream used for item drops and fluid updates.
        LevelRandom audio(static_cast<std::int64_t>(Rng::derive_seed({ctx.now(), static_cast<std::uint32_t>(pos.x),
                          static_cast<std::uint32_t>(pos.y), static_cast<std::uint32_t>(pos.z), event})));
        const float pitch = .7f * (1.f + .2f * audio.next_float());
        ctx.record(TraceKind::sponge_sound, pos, 1, std::bit_cast<std::uint32_t>(pitch));
    }
}

void placement(RuleContext& ctx, BlockPos pos, contracts::PlayerKey player) {
    const auto name = name_of(ctx.block(pos));
    if (name == "sponge" || name == "wet_sponge")
        ctx.record(TraceKind::sponge_sound, pos, name == "sponge" ? 2 : 3, player.hi, player.lo);
}
} // namespace circuit::gameplay::detail::sponge
