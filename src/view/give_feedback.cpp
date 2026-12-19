// SPDX-License-Identifier: AGPL-3.0-only
#include "give_feedback.hpp"
#include <circuit/protocol/content.hpp>
#include <cmath>
#include <stdexcept>

namespace circuit::view {

protocol::Bytes send_given_item(const server::Wire& wire, net::ConnId recipient, const GivenItem& item, net::Outbox& out) {
    const auto& tables = *protocol::ContentTables::for_protocol(wire.protocol());
    const auto& stack = item.stack;
    if (!item.number || !contracts::finite(item.position) || !contracts::finite(item.velocity) || !std::isfinite(item.yaw) ||
        stack.item <= 0 || !tables.item_name(stack.item) || stack.count < 1 || stack.count > contracts::max_stack_size ||
        stack.damage < 0 || (!stack.components.empty() && stack.components.protocol() != wire.protocol()))
        throw std::invalid_argument("invalid given item");

    // Encode the complete group before opening the bundle. Both protocols
    // include velocity at spawn. Only 769 repeats it after the stack.
    const auto delimiter = protocol::Writer().varint(wire.ids().id(
        protocol::State::play, protocol::Bound::clientbound, "bundle_delimiter")).take();
    const auto spawn = wire.spawn_entity(item.number, item.uuid, tables.entity_type("minecraft:item").value(),
                                         item.position, 0, std::fmod(item.yaw, 360.f), 0, 0, item.velocity);
    auto metadata = wire.item_metadata(item.number, stack);
    const auto motion = wire.protocol() == 769 ? wire.entity_motion(item.number, item.velocity) : protocol::Bytes{};
    out.send(recipient, delimiter);
    out.send(recipient, spawn);
    out.send(recipient, metadata);
    if (!motion.empty()) out.send(recipient, motion);
    out.send(recipient, delimiter);
    return metadata;
}

} // namespace circuit::view
