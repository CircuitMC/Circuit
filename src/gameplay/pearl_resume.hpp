// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// Check before an avatar is changed. Ticket IDs are picked only after
// all commands, so an intervening ticket removal cannot undo the join.
[[nodiscard]] inline contracts::Result<void> check_pearl_return(
    RuleContext& ctx, const contracts::CommandBody& body, std::uint64_t next) {
    contracts::PlayerKey owner{};
    if (const auto* p = std::get_if<contracts::PlayerResume>(&body)) owner = p->player;
    else if (const auto* p = std::get_if<contracts::PlayerRespawn>(&body)) owner = p->player;
    else if (const auto* p = std::get_if<contracts::PlayerPresence>(&body); p && p->present) owner = p->player;
    else return {};
    const auto* inv = ctx.peek_player(owner);
    if (!inv || inv->pearls.empty()) return {};
    if (inv->pearls.size() > UINT64_MAX - next || ctx.now() >= UINT64_MAX - 41)
        return std::unexpected(contracts::ErrorCode::capacity_exceeded);
    TicketSet probe;
    for (const auto& pearl : inv->pearls) {
        const auto pos = contracts::chunk_of(contracts::block_of(pearl.position));
        if (!probe.hold_pearl(pos, pearl.dimension, ctx.now() + 1, ctx.bundle().limits))
            return std::unexpected(contracts::ErrorCode::out_of_bounds);
    }
    return {};
}

} // namespace circuit::gameplay::detail
