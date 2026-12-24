// SPDX-License-Identifier: AGPL-3.0-only
#include "respawn.hpp"
#include "../server/wire.hpp"
#include <stdexcept>

namespace circuit::view {

void send_respawn_level(const server::Wire& wire, net::ConnId id, const RespawnLevel& s, net::Outbox& out) {
    // The height is folded for the client. The columns of a world always fit.
    if (!protocol::packable({s.spawn.x, 0, s.spawn.z}) || !(s.tick_rate >= 1 && s.tick_rate <= 10000) ||
        s.steps > INT32_MAX || (s.steps && !s.frozen))
        throw std::invalid_argument("invalid respawn level settings");
    out.send(id, wire.initialize_border(s.border, s.portal_limit));
    out.send(id, wire.set_time(s.world_age, s.day_time, s.daylight_cycle));
    out.send(id, wire.spawn_position(s.spawn, s.angle));
    out.send(id, wire.game_event(13, 0));
    out.send(id, wire.ticking_state(s.tick_rate, s.frozen));
    out.send(id, wire.ticking_step(static_cast<std::int32_t>(s.steps)));
}

void send_portal_effect(const server::Wire& wire, net::ConnId id, net::Outbox& out) {
    out.send(id, wire.level_event(1032, {}, 0));
}

} // namespace circuit::view
