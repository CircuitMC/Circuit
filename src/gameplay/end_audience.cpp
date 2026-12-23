// SPDX-License-Identifier: AGPL-3.0-only
#include "end_arena.hpp"
#include <stdexcept>

namespace circuit::gameplay::detail::arena {

bool running(const TicketSet& tickets, Tick now) {
    return std::ranges::any_of(tickets.list(), [=](const Ticket& ticket) {
        return ticket.type == contracts::TicketType::dragon && ticket.center == ChunkPos{} &&
               !ticket.radius && ticket.level == 24 && ticket.dimension == contracts::DimensionId::the_end &&
               ticket.expires > now;
    });
}

bool refresh(RuleContext& ctx, TicketSet& tickets) {
    if (ctx.dimension() != contracts::DimensionId::the_end || ctx.bundle().rules->id != contracts::portal_rules)
        return false;
    auto* state = ctx.end_fight();
    const auto players = ctx.presences();
    if (players.empty() && (!state || !running(tickets, ctx.now()))) return false;
    if (!state) {
        // A forced column or an item arriving through a portal is not
        // an audience. The running clock still started with the level.
        state = ctx.end_fight(true);
        if (!state) return false;
        state->audience_clock = static_cast<std::uint8_t>((ctx.now() % 20 + 19) % 20);
    }
    if (++state->audience_clock < 20) return false;
    state->audience_clock = 0;
    bool present = false;
    for (const auto& p : players) {
        if (p.spectator) continue;
        const auto* owner = ctx.peek_player(p.player);
        if (owner && owner->avatar && (owner->avatar->living.dead || owner->avatar->awaiting_credits)) continue;
        const auto [x, y, z] = p.position;
        if (x*x + (y-128)*(y-128) + z*z <= 192*192) {
            present = true;
            break;
        }
    }
    if (!present) return false;
    // Use an expiring lease. A restart with no connected players cannot
    // leave a permanent dragon ticket. Never remove a caller's ticket.
    const auto now = ctx.now();
    if (running(tickets, now)) return false;
    std::uint32_t free = 2;
    for (const auto& ticket : tickets.list()) {
        if (ticket.id == free) {
            if (free == UINT32_MAX) throw std::overflow_error("End fight ticket ids exhausted");
            ++free;
        } else if (ticket.id > free) break;
    }
    if (!tickets.add({free, {}, 0, contracts::TicketType::dragon, 24, 20},
                     contracts::DimensionId::the_end, now, ctx.bundle().limits))
        throw std::overflow_error("End fight ticket outside limits");
    return true;
}

} // namespace circuit::gameplay::detail::arena
