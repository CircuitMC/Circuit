// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/wire.hpp"
#include <circuit/net/link.hpp>

namespace circuit::view {

struct GivenItem {
    std::int32_t number{};
    protocol::Uuid uuid{};
    contracts::Vec3 position{}, velocity{};
    float yaw{};
    server::WireStack stack{};
};

// The caller supplies the authoritative item and the recipient's entity number.
// Queue the initial bundle and return its unframed metadata for a later update.
// Sound, inventory synchronization, repeat order and flushing belong to the caller.
[[nodiscard]] protocol::Bytes send_given_item(const server::Wire& wire, net::ConnId recipient,
                                             const GivenItem& item, net::Outbox& out);

} // namespace circuit::view
