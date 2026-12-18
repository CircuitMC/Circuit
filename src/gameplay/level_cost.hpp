// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/experience.hpp>

namespace circuit::gameplay::detail {

// An anvil or enchanting table normally takes levels without changing total
// points. The player also sees progress reset when a debit goes below zero.
inline void spend_levels(RuleContext& ctx, PlayerInventory& inv, BlockPos at, std::int32_t cost) {
    const auto total = inv.xp_total;
    const auto level = inv.xp_level;
    const auto progress = inv.xp_progress;
    experience::give_levels(inv, -cost);
    if (inv.xp_total != total || (contracts::has_player_rules(ctx.bundle().rules->id) &&
                                 (inv.xp_level != level || inv.xp_progress != progress)))
        ctx.record(TraceKind::player_experience_changed, at, inv.player.hi, inv.player.lo,
                   static_cast<std::uint64_t>(static_cast<std::uint32_t>(inv.xp_total)));
}

} // namespace circuit::gameplay::detail
