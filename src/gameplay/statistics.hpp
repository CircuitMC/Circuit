// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/items.hpp>
#include <stdexcept>

namespace circuit::gameplay::statistics {

using enum contracts::StatisticKind;

// All arguments here come from committed gameplay and static registries.
// A missing entry is a programming error, never an alternative stat.
inline void count(RuleContext& ctx, PlayerInventory& inv, contracts::StatisticKind kind, std::string_view id,
                  std::int32_t amount = 1) {
    if (ctx.bundle().rules->id != contracts::portal_rules || amount <= 0) return;
    if (!inv.statistics.add(ctx.bundle().protocol, kind, id, amount))
        throw std::logic_error("invalid committed statistic");
    score_events::statistic(ctx, inv, kind, id, amount);
}

inline void award(RuleContext& ctx, PlayerInventory& inv, std::string_view id, std::int32_t amount = 1) {
    count(ctx, inv, custom, id, amount);
}

inline void reset(RuleContext& ctx, PlayerInventory& inv, std::string_view id) {
    if (ctx.bundle().rules->id == contracts::portal_rules && !inv.statistics.set(ctx.bundle().protocol, custom, id, 0))
        throw std::logic_error("invalid statistic reset");
    score_events::statistic(ctx, inv, custom, id, 0, true);
}

inline void tick(RuleContext& ctx, PlayerInventory& inv, bool dead, bool sleeping) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return;
    award(ctx, inv, "minecraft:play_time");
    award(ctx, inv, "minecraft:total_world_time");
    if (!dead) award(ctx, inv, "minecraft:time_since_death");
    if (!sleeping) award(ctx, inv, "minecraft:time_since_rest");
}

inline void item(RuleContext& ctx, PlayerInventory& inv, contracts::StatisticKind kind, std::uint16_t type,
                 std::int32_t amount = 1) {
    if (ctx.bundle().rules->id != contracts::portal_rules) return;
    if (const auto* info = items::info(type)) count(ctx, inv, kind, info->name, amount);
}

inline void received(RuleContext& ctx, PlayerInventory& inv, living::DamageStatistics damage) {
    if (damage.taken) award(ctx, inv, "minecraft:damage_taken", damage.taken);
    if (damage.absorbed) award(ctx, inv, "minecraft:damage_absorbed", damage.absorbed);
    if (damage.resisted) award(ctx, inv, "minecraft:damage_resisted", damage.resisted);
}

inline void defeat(RuleContext& ctx, PlayerInventory& inv, std::string_view type, std::string_view victim) {
    score_events::kill(ctx, inv, type == "minecraft:player", victim);
    if (type == "minecraft:player") {
        award(ctx, inv, "minecraft:player_kills");
    } else {
        award(ctx, inv, "minecraft:mob_kills");
        count(ctx, inv, killed, type);
    }
}

inline void session(RuleContext& ctx, PlayerInventory& inv, contracts::StatisticAction action) {
    if (action == contracts::StatisticAction::death_screen) {
        tick(ctx, inv, true, false);
        return;
    }
    award(ctx, inv, "minecraft:leave_game");
}

} // namespace circuit::gameplay::statistics
