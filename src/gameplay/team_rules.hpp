// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/scoreboard.hpp>

namespace circuit::gameplay::team_rules {
using contracts::PlayerKey;

inline const Scoreboard::Team* side(RuleContext& ctx, PlayerKey player) {
    const auto* board = ctx.active_scores();
    if (!board || board->teams().empty() || player == PlayerKey{}) return nullptr;
    const auto* inv = ctx.peek_player(player);
    return inv ? board->team_for(inv->profile.command_name) : nullptr;
}

inline const Scoreboard::Team* side(RuleContext& ctx, entity::Uuid id) {
    const auto* board = ctx.active_scores();
    if (!board || board->teams().empty() || id == entity::Uuid{}) return nullptr;
    return board->team_for(id.text());
}

template<class Left, class Right>
inline bool allied(RuleContext& ctx, Left first, Right second) {
    const auto* source = side(ctx, first);
    return source && source == side(ctx, second);
}

inline bool protected_player(RuleContext& ctx, PlayerKey owner, PlayerKey other) {
    const auto* source = side(ctx, owner);
    return source && !source->friendly_fire && source == side(ctx, other);
}

// Each participant may veto the contact. Unassigned entities are not allies.
// The names mislead: pushOtherTeams keeps to allies, pushOwnTeam to the
// others (creatures/team_table on both releases). Rule sets before v15 took
// them at their word.
template<class Left, class Right>
inline bool collides(RuleContext& ctx, Left first, Right second) {
    const auto* a = side(ctx, first);
    const auto* b = side(ctx, second);
    const bool allies = a && a == b;
    const bool reversed = ctx.bundle().rules->id == contracts::portal_rules;
    const auto allows = [allies, reversed](const Scoreboard::Team* team) {
        if (!team || !team->collision) return true;
        return team->collision == (allies == reversed ? 2 : 3);
    };
    return allows(a) && allows(b);
}
} // namespace circuit::gameplay::team_rules
