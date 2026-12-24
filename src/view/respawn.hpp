// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/border.hpp>
#include <circuit/net/link.hpp>

namespace circuit::server {
class Wire;
}

namespace circuit::view {

struct RespawnLevel {
    protocol::WirePosition spawn;
    float angle{};
    std::int64_t world_age{}, day_time{};
    bool daylight_cycle{true};
    float tick_rate{20};
    bool frozen{};
    std::uint32_t steps{};
    std::int32_t portal_limit{29'999'984};
    contracts::WorldBorder border{};
};

// The uninterrupted level update shared by a live respawn after death
// and a dimension change. Position, permissions and inventory have
// different ordering in the two flows and remain with the caller.
void send_respawn_level(const server::Wire&, net::ConnId, const RespawnLevel&, net::Outbox&);

// Only for entering through a portal, after restoring the held slot.
void send_portal_effect(const server::Wire&, net::ConnId, net::Outbox&);

} // namespace circuit::view
