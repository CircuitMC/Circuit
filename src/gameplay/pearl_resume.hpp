// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/context.hpp>
#include "root_boat.hpp"

namespace circuit::gameplay::detail {

// The ticket of a flight reaches two more columns, which do not exist next
// to the world border. There the pearl only gets its own column back.
[[nodiscard]] inline bool hold_returning_pearl(TicketSet& tickets, const SavedPearl& pearl, Tick now,
                                               const contracts::RuleLimits& limits) {
    const auto column = contracts::chunk_of(contracts::block_of(pearl.position));
    return tickets.hold_pearl(column, pearl.dimension, now, limits) ||
           boats::hold_root(tickets, column, pearl.dimension, now, limits);
}

// Check before an avatar is changed. Ticket IDs are picked only after
// all commands, so an intervening ticket removal cannot undo the join.
[[nodiscard]] inline contracts::Result<void> check_pearl_return(
    RuleContext& ctx, const contracts::CommandBody& body, std::uint64_t next) {
    contracts::PlayerKey owner{};
    if (const auto* p = contracts::get_if<contracts::PlayerResume>(&body)) owner = p->player;
    else if (const auto* p = contracts::get_if<contracts::PlayerRespawn>(&body)) owner = p->player;
    else if (const auto* p = contracts::get_if<contracts::PlayerPresence>(&body); p && p->present) owner = p->player;
    else return {};
    const auto* inv = ctx.peek_player(owner);
    if (!inv) return {};
    if (!inv->saved_boat.empty()) {
        if (!inv->avatar || !boats::valid_parked(*inv)) return std::unexpected(contracts::ErrorCode::not_usable);
        if (inv->saved_boat.size() > UINT64_MAX - next || ctx.now() >= UINT64_MAX - 1)
            return std::unexpected(contracts::ErrorCode::capacity_exceeded);
        TicketSet test;
        if (!boats::hold_root(test, chunk_of(block_of(inv->saved_boat.front().position)),
                              inv->avatar->dimension, ctx.now() + 1, ctx.bundle().limits))
            return std::unexpected(contracts::ErrorCode::out_of_bounds);
        next += inv->saved_boat.size();
    }
    if (inv->pearls.empty()) return {};
    if (inv->pearls.size() > UINT64_MAX - next || ctx.now() >= UINT64_MAX - 41)
        return std::unexpected(contracts::ErrorCode::capacity_exceeded);
    TicketSet probe;
    for (const auto& pearl : inv->pearls)
        if (!hold_returning_pearl(probe, pearl, ctx.now() + 1, ctx.bundle().limits))
            return std::unexpected(contracts::ErrorCode::out_of_bounds);
    return {};
}

} // namespace circuit::gameplay::detail
