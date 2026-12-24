// SPDX-License-Identifier: AGPL-3.0-only
#include "growth.hpp"

// The dragon egg leaving when a player uses or attacks it (dragon_egg,
// recorded on the official 1.21.8 server; minecraft.wiki "Dragon Egg"). It
// tries up to 1000 cells, each up to 15 blocks away along x and z and 7 along
// y, a distance being the difference of two draws; the first that is air
// takes it, then its own cell empties. It falls as sand does, but looks below
// itself five ticks after it is placed or updated (falling.cpp).
namespace circuit::gameplay::detail::growth {

bool dragon_egg(BlockState s) { return s.is(BlockType::other) && name_of(s) == "dragon_egg"; }

void teleport_egg(RuleContext& ctx, BlockPos pos, BlockState s) {
    const auto away = [&](std::int32_t bound) {
        const auto forth = ctx.random_int(bound);
        return forth - ctx.random_int(bound);
    };
    for (int i = 0; i < 1000; ++i) {
        const auto x = pos.x + away(16);
        const auto y = pos.y + away(8);
        const auto z = pos.z + away(16);
        const BlockPos to{x, y, z};
        if (!ctx.world().contains_y(y) || !ctx.block(to).is_air()) continue;
        set_block(ctx, to, s);
        set_block(ctx, pos, blocks::air());
        return;
    }
}

} // namespace circuit::gameplay::detail::growth
